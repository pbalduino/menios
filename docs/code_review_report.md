# Relatório de Revisão de Código — meniOS

Revisão do kernel (~47k linhas em `src/` + `include/`) e do userland (libc, CRT, mosh, apps em `app/`). Achados verificados manualmente lendo o código-fonte citado; itens dos agentes que se mostraram falsos positivos (ex.: `multiply_will_overflow()` em `user/libc/stdio.c`, que na verdade tem lógica e uso corretos; e o NULL-check de `root` em `app/ls/ls.c`, que já existe na linha 35) foram removidos.

---

## 1. Críticos (afetam memória/correção de forma direta)

### 1.1 Corrigido — liberação de páginas no rollback de `vm_region_grow_down`/`vm_region_grow_up`
**Arquivo:** `src/kernel/user/vm_region.c` (falha de `proc_register_user_segment()` nas duas funções).

**Achado original:** a página física era devolvida ao alocador sem remover seu mapeamento, permitindo reutilização enquanto o processo ainda tinha acesso a ela. Isso comprometia o isolamento entre processos e podia causar corrupção de memória.

**Reverificação:** o commit `80ea509e` já havia adicionado `pmm_unmap_page_in_root()` nos dois caminhos. Porém, essa função também libera o frame físico (`src/kernel/mem/pmm.c`), e o `pmm_free_pages()` subsequente provocava uma segunda liberação. A sugestão original deste relatório, de chamar ambas as funções, estava incorreta.

**Correção atual:** manter apenas `pmm_unmap_page_in_root()` quando o registro do segmento falhar. A liberação explícita continua necessária quando o próprio mapeamento falha. Os limites comprometidos da região só são atualizados após o registro bem-sucedido.

**Testes de regressão:** `test/test_vm_region.c`, executado por `make test-vm-region` e integrado a `make test`, cobre crescimento para cima e para baixo nos cenários de sucesso, falha de alocação, falha de mapeamento e falha de registro. Os oito testes passam com a correção; contra a versão anterior, os dois testes de falha de registro detectam duas liberações em vez de uma. As dependências de memória são simuladas nesses testes; eles verificam o rollback, não a execução real de instruções de paginação.

**Validação adicional:** a suíte completa `make test` e a compilação da imagem de teste concluíram com sucesso no Docker. No QEMU, a imagem chegou à montagem da raiz FAT32, criação do processo `init` e primeiro despacho de processos; a chegada ao shell não foi confirmada. Os demais achados deste relatório não foram reverificados nesta atualização.

### 1.2 HPET nunca é encontrado — busca a tabela ACPI errada
**Arquivo:** `src/kernel/timer/hpet.c:13`

```c
uacpi_status ret = uacpi_table_find_by_signature("APIC", &tbl);
```

A função `hpet_timer_initialize()` procura a assinatura `"APIC"` em vez de `"HPET"`. A mensagem de erro logo abaixo até menciona "unable to find HPET table", indicando que é erro de digitação. O HPET nunca é inicializado corretamente — o sistema sempre cai para outro timer.

**Sugestão:** trocar para `uacpi_table_find_by_signature("HPET", &tbl)`.

### 1.3 `kmalloc`/`getentry()` sem checagem de NULL na inicialização da APIC
**Arquivo:** `src/kernel/arch/x86_64/apic.c:155-165`

```c
ioapics = (ioapicdesc_t*)kmalloc(sizeof(ioapicdesc_t) * iocount);
...
for(size_t i = 0; i < iocount; ++i) {
  struct acpi_madt_ioapic *entry = getentry(ACPI_MADT_ENTRY_TYPE_IOAPIC, i);
  ioapics[i].addr = ...;          // ioapics pode ser NULL
  ...entry->address...            // entry pode ser NULL
```

Nenhum dos dois ponteiros é validado antes do uso. Falha de alocação ou uma MADT malformada causa dereference de NULL durante o boot.

**Sugestão:** validar `ioapics != NULL` logo após o `kmalloc`, e `entry != NULL` dentro do loop, abortando a inicialização com log claro em vez de crashar.

### 1.4 Código morto duplicado em `fat32_create_entry` (indício de bug por copy-paste)
**Arquivo:** `src/kernel/fs/fat32/fat32.c:2370-2377`

```c
    if(out_info) {
      *out_info = existing;
    }
    return true;
    if(out_info) {     // inalcançável
      *out_info = existing;
    }
    return true;
  }
```

O bloco depois do primeiro `return true;` é inalcançável. Isoladamente é inofensivo, mas é sinal de um merge/edição malfeita — vale revisar se a lógica pretendida não era outra (ex.: um dos blocos deveria estar em um branch diferente).

**Sugestão:** remover as linhas duplicadas; usar isso como gatilho para revisar o histórico de mudanças desse trecho.

### 1.5 Overflow de `offset + length` em `fat32_write_chain`
**Arquivo:** `src/kernel/fs/fat32/fat32.c:2108`

```c
if(info->first_cluster == 0 || offset + length > info->size)
```

Soma sem checagem de overflow. Se `offset` e `length` (vindos, em última instância, de uma chamada de `write()`/`lseek()` do usuário) somarem além de `SIZE_MAX`, o wraparound pode contornar a validação e permitir escrita fora do tamanho alocado do arquivo.

**Sugestão:** `if(offset > info->size || length > info->size - offset)`.

### 1.6 Espaço insuficiente reservado para entradas LFN ao remover arquivos com nomes longos
**Arquivo:** `src/kernel/fs/fat32/fat32.c:2608-2610` (`fat32_directory_find_free_entries` / remoção)

Os buffers fixos (`history[32]`, `targets[32]`) podem não acomodar o número de entradas LFN exigido por um nome de arquivo próximo do limite de 255 caracteres (até ~20 entradas LFN + 1 SFN, o que cabe, mas a lógica de cálculo de `required` versus o tamanho desses arrays merece reconfirmação para os casos de borda perto do limite).

**Impacto:** possível falha silenciosa ao remover arquivos com nomes longos (a função retorna `false` sem mensagem clara para o chamador final).

**Sugestão:** revisar o dimensionamento dos arrays versus o pior caso real de entradas LFN e adicionar log explícito quando a remoção falhar por esse motivo.

---

## 2. Altos (corrupção potencial de dados / negação de serviço)

### 2.1 Loops de espera ocupada sem timeout em drivers de hardware
**Arquivos:**
- `src/kernel/drivers/input/ps2kb/ps2kb.c:252` — `while (inb(PS2_COMMAND_PORT) & 0x02);`
- `src/kernel/drivers/block/ahci/ahci.c:512,520` — `while(regs->cmd & HBA_PxCMD_CR)`

Se o controlador PS/2 ou AHCI não responder (hardware com defeito, ou em alguns emuladores/VMs), o kernel trava indefinidamente nesse loop durante a inicialização — sem possibilidade de fallback ou mensagem de diagnóstico.

**Sugestão:** adicionar contagem de tentativas ou timeout baseado em `ns_from_boot()` (já usado em outras partes do AHCI), retornando erro em vez de travar.

### 2.2 Possível corrupção de DMA por underflow em `byte_count - 1`
**Arquivo:** `src/kernel/drivers/block/ahci/ahci.c:697`

```c
prdt->dbc = (uint32_t)(ctx->byte_count - 1) | (1u << 31);
```

Se `byte_count` for `0`, a subtração faz underflow para `UINT32_MAX`, descrevendo uma transferência DMA absurdamente grande para o controlador.

**Sugestão:** validar `byte_count > 0` (e dentro do limite máximo de PRDT) antes de montar o descritor.

### 2.3 Race condition na limpeza de assinaturas de IRQ
**Arquivo:** `src/kernel/arch/x86_64/irq.c:375-382`

A checagem de `active_calls == 0 && dispatch_depth == 0` e a posterior chamada a `irq_prune_removed()` não parecem ser atômicas em relação a uma IRQ que dispare entre os dois passos, podendo deixar handlers marcados para remoção presos indefinidamente (memory/handler leak).

**Sugestão:** manter a checagem e o prune sob o mesmo lock/seção crítica.

### 2.4 Adiado — permissões de `kill()` dependem do suporte a múltiplos usuários
**Arquivo:** `src/kernel/syscall/syscall.c:2106-2139`

```c
proc_info_p target = proc_find_by_pid((uint32_t)pid);
...
if(target == &kernel_process_info) { ... -EPERM ... }
int rc = proc_signal_send(target, signo);
```

Qualquer processo pode enviar qualquer sinal (inclusive `SIGKILL`) a qualquer outro processo do usuário, sem checagem de dono/UID — único alvo protegido é o processo do próprio kernel.

**Impacto atual:** o sistema opera com usuário único. Uma checagem de UID compartilhado por todos os processos não mudaria esse comportamento nem isolaria aplicações do mesmo usuário. A ausência de controle por dono deverá ser tratada antes de oferecer isolamento entre usuários.

**Decisão de prioridade (2026-12-07):** suporte a múltiplos usuários é uma feature *nice to have*, adiada e sem prazo. Este item sai da fila de correções de alta prioridade e fica vinculado ao [roadmap de múltiplos usuários](road/road_to_multiuser.md). A implementação futura deverá definir identidades, herança de credenciais e regras de autorização de sinais em conjunto. Não introduzir agora infraestrutura de usuários ou permissões para resolver este achado isoladamente.

**Critério para retomada:** priorização explícita da feature de múltiplos usuários. Até lá, priorizar bugs confirmados de memória, integridade de dados e estabilidade. Uma eventual proteção especial para processos essenciais, como `init`, é uma decisão independente e não foi aprovada nesta atualização.

### 2.5 TOCTOU em cópia para buffer de usuário no `listdir`
**Arquivo:** `src/kernel/syscall/syscall.c` (`listdir_iter_callback`, em torno de linhas 543-567, e linha ~1589)

A acessibilidade do buffer do usuário é validada (`proc_user_buffer_accessible`) e, em seguida, há um `memcpy` direto para esse endereço. Entre a checagem e a cópia (ou entre cópias sucessivas dentro do mesmo `listdir`), outra thread do mesmo processo pode desmapear a região, levando a fault dentro do kernel. O terminador nulo final também é escrito sem nova checagem de acessibilidade.

**Sugestão:** preferir formatar em buffer kernel e copiar para o usuário com uma rotina única de "copy out" ao final, ou usar uma função segura que trate o fault como erro recuperável (ex.: `copy_to_user`-style com `EFAULT` em vez de crash).

### 2.6 `strcat()` em `app/mosh/mosh.c` para concatenar candidatos de autocompletar
**Arquivo:** `app/mosh/mosh.c:3655, 3801, 3829, 3844`

O código verifica `str_len(new_token) + str_len(matches[i]) >= sizeof(new_token)` antes de chamar `strcat()`, mas usar `strcat` em vez de uma função com limite explícito (`strlcat`/cópia manual com tamanho) deixa a segurança inteiramente dependente dessa pré-checagem estar sempre correta em todos os call sites — um único ponto esquecido no futuro vira overflow.

**Sugestão:** centralizar em uma função helper `safe_append(dst, dst_cap, src)` usada em todos os pontos, eliminando a necessidade de repetir a conta manualmente.

### 2.7 `sprintf()` sem checagem de truncamento em `perror()`
**Arquivo:** `user/libc/stdio.c:1367-1385`

Usa `sprintf()` em buffers fixos de 256 bytes para montar a mensagem de erro. Mensagens de `strerror()` muito longas (ou prefixos grandes passados pelo chamador) podem truncar/overflow silenciosamente.

**Sugestão:** trocar por `snprintf()` com o tamanho do buffer.

---

## 3. Médios

| # | Local | Problema | Sugestão |
|---|---|---|---|
| 3.1 | `src/kernel/ipc/shm.c:39-48` (`align_page_count`) | Conversão de `size` para número de páginas pode dar overflow para tamanhos próximos de `SIZE_MAX`, alocando menos páginas que o solicitado | Checar overflow antes da divisão/round-up |
| 3.2 | `src/kernel/block/block_cache.c:327` | Incremento de `bcache_dirty_count` não atômico com a checagem de `bh->dirty` | Tornar a sequência check+set+increment atômica ou protegida por lock já existente no cache |
| 3.3 | `src/kernel/block/block_cache.c:188` | `victim->block_size = device->block_size` sem validar limite máximo (`BCACHE_MAX_BLOCK_BYTES`) antes de usos subsequentes de `memcpy` | Validar `0 < block_size <= BCACHE_MAX_BLOCK_BYTES` ao registrar o device |
| 3.4 | `src/kernel/fs/fat32/fat32.c:1032` (`fat32_generate_sfn`) | Laço de resolução de colisão de nome curto tenta até 1.000.000 de variações antes de desistir | Reduzir para algo como 10k e logar quando esgotar, facilitando diagnosticar diretórios patológicos |
| 3.5 | `src/kernel/fs/fat32/fat32.c:2468-2493` (`fat32_create_entry`) | Falha ao fazer flush da FAT é logada mas a função ainda retorna sucesso | Propagar falha do flush como falha da criação da entrada (ou documentar explicitamente o trade-off) |
| 3.6 | `app/mosh/mosh.c:1259-1335` | Nome de variável truncado quando excede `MOSH_MAX_VAR_NAME` é tratado com uma flag, mas vale dupla-checagem nos call sites que usam o nome truncado | Garantir que todo path de overflow trate como literal, nunca como expansão parcial |
| 3.7 | `user/libc/stdio.c` (`fopen`, em torno de linha 354-369) | Em caso de falha ao alocar o buffer interno após alocar o `FILE`, o ponteiro liberado não é zerado localmente | Baixo risco hoje (função retorna `NULL`), mas zerar por hábito defensivo evita problema se o código crescer |

---

## 4. Observações de qualidade / manutenibilidade (não são bugs, mas valem nota)

- **Duplicação entre os pequenos apps de `app/`** (`cat`, `head`, `touch`, `stat`, `realpath`, etc.): muitos repetem a mesma lógica de parsing de argumentos e tratamento de erro de I/O. Um helper comum em `user/libc` reduziria repetição.
- **`qsort()` em `user/libc/stdlib.c:1882-1901`** está implementado como seleção/bubble sort O(n²), não quicksort. Aceitável para um SO hobby, mas o nome da função pode induzir expectativa de desempenho O(n log n) em quem a usa (ex.: `malloc_stress`, `ps`).
- **Funções longas e com muita lógica aninhada** em `fat32.c` e `mosh.c` (ex.: parsing de comandos, manipulação de entradas de diretório) dificultam revisão futura — candidatas a quebrar em funções menores quando forem tocadas de novo.
- **Mensagens de erro inconsistentes**: alguns caminhos de erro fazem `serial_printf` detalhado, outros falham silenciosamente (ex.: truncamento de saída do `ps`, item 3.5 acima). Padronizar ajudaria no diagnóstico em hardware real, que é a meta atual do projeto segundo o README.

---

## 5. Itens descartados na verificação manual (falsos positivos dos agentes)

Para transparência, estes achados foram levantados inicialmente mas **não se confirmaram** ao ler o código:

- `multiply_will_overflow()` em `user/libc/stdio.c:320-330`: a lógica está correta (retorna `true` quando NÃO há overflow) e todos os call sites (`fread`/`fwrite`) usam `if(!multiply_will_overflow(...))` de forma consistente com isso.
- NULL-check de `root`/`base` em `app/ls/ls.c`: a função `normalize_path` já trata `base == NULL` com fallback para `"/"` (linha 35); não há dereference de NULL.
- Validação de `max_entries` em `clone_user_vector` (`syscall.c`): `max_entries` é uma constante interna do kernel (`EXECVE_MAX_ARGS`/`EXECVE_MAX_ENVP` = 64), não controlada pelo usuário, e cada ponteiro do vetor já é validado individualmente dentro do loop.

---

## Resumo de prioridade de correção

**Diretriz atual:** priorizar bugs confirmados de memória, integridade de dados e estabilidade. O item 2.4 está adiado junto com o suporte opcional a múltiplos usuários, sem prazo e fora da fila atual de correções.

1. **`vm_region_grow_down`/`grow_up`** (1.1) — **corrigido e coberto por testes de regressão**; removida também a liberação duplicada introduzida na primeira correção.
2. **HPET com assinatura errada** (1.2) — bug trivial de digitar, fácil de corrigir, timer nunca funciona.
3. **NULL checks na inicialização da APIC** (1.3) — pode quebrar o boot em hardware real, que é a meta atual do projeto.
4. **Overflow em `fat32_write_chain`** (1.5) e **loops sem timeout em PS/2/AHCI** (2.1) — relevantes para a meta de "bring-up em hardware real".
5. Demais itens médios/qualidade podem ser tratados de forma incremental.
