# Relatório de Revisão de Código — meniOS

Atualizado em 2026-12-07, após conferência dos itens do relatório original contra o código em `646099fa`.

Este documento lista pendências atuais. Itens já resolvidos e alegações que não se sustentaram na leitura do código foram removidos; o histórico está disponível no Git. Os identificadores antigos foram preservados nas pendências para manter as referências. Achados novos usam o prefixo **N** e não representam o problema original ainda aberto.

**Prioridade:** memória, integridade de dados e estabilidade. Suporte a múltiplos usuários permanece opcional, adiado e sem prazo.

A verificação desta atualização foi estática. Não foram executados novos testes nem reproduzidas falhas de hardware; hipóteses dependentes de concorrência ou de casos de borda estão identificadas como investigação.

## Pendência prioritária confirmada no código

### N1. AHCI — reconfiguração e liberação de DMA sem confirmar a parada do controlador

**Origem:** achado novo durante a reverificação do antigo item 2.1. Os loops citados naquele item já possuem timeout; a pendência atual é o tratamento do erro após o timeout.

**Arquivo:** `src/kernel/drivers/block/ahci/ahci.c`.

**Evidências:**

- `ahci_port_stop()` (linha 507) retorna `void`. Se a espera por `CR` ou `FR` falhar, retorna sem informar ao chamador que a parada não foi confirmada.
- `ahci_port_configure_dma()` (linha 572) chama essa função e continua escrevendo os endereços de command list e FIS nos registradores, independentemente do resultado da parada.
- `ahci_port_initialize()` (linhas 415–417) chama a parada após falha de identificação e libera os buffers de DMA em seguida, mesmo se a parada tiver expirado.
- `ahci_port_identify()` (linhas 835–838) também libera seu buffer ao receber falha do comando, antes da tentativa de parada feita pelo chamador. O comando pode ter falhado por timeout enquanto ainda estava pendente.

**Impacto potencial:** o controlador pode continuar acessando buffers liberados ou receber novos endereços enquanto ainda está ativo, causando corrupção de memória e instabilidade. O fluxo inseguro está presente no código; sua manifestação depende do estado do hardware e ainda não foi reproduzida.

**Correção proposta:** propagar o resultado da parada, impedir reconfiguração enquanto o controlador estiver ativo e garantir que todos os buffers envolvidos permaneçam válidos até a parada ou recuperação segura. A limpeza do buffer de identificação também deve respeitar essa condição.

**Validação necessária:** simular timeout de `CR`, de `FR` e do comando de identificação; verificar que os endereços não são reprogramados e os buffers não são liberados prematuramente. Cobrir também parada bem-sucedida e falhas de alocação anteriores à ativação do DMA.

## Pontos a investigar — não classificados como bugs confirmados

### N2. LFN — validar nomes longos atravessando limites de cluster

**Arquivo:** `src/kernel/fs/fat32/fat32.c`, funções `fat32_iterate_directory()` e `fat32_remove_entry_internal()`.

A alegação de arrays insuficientes do antigo item 1.6 foi descartada: um nome de 255 caracteres ocupa até 20 entradas LFN mais uma SFN, cabendo em `history[32]` e `targets[32]`. A remoção também verifica os limites antes de preencher os alvos.

Permanece uma investigação distinta: em `fat32_iterate_directory()`, o nome LFN e o contador de entradas são reinicializados dentro do loop de clusters. É necessário verificar leitura, localização e remoção quando uma sequência LFN atravessa essa fronteira, incluindo nomes próximos de 255 caracteres. Essa hipótese não foi reproduzida nesta atualização e não justifica classificar o dimensionamento dos arrays como crítico.

### 2.5 Cópia para usuário — validar a hipótese de desmapeamento concorrente

**Arquivos:** `src/kernel/syscall/syscall.c`, `listdir_iter_callback()` e `syscall_listdir_handler()`; `src/kernel/proc/proc.c`, `proc_user_copy_out()` (linha 1952).

O problema local descrito originalmente foi alterado: `listdir` já monta cada linha em buffer do kernel e usa `syscall_copy_to_user()`, inclusive para o terminador nulo. Não há mais o `memcpy` direto descrito no callback.

A rotina compartilhada `proc_user_copy_out()` ainda valida/prepara o intervalo com `proc_user_touch_range()` e depois executa `memcpy`. O nome da rotina, por si só, não comprova proteção contra um desmapeamento concorrente. Antes de propor outra mudança, verificar se o modelo atual permite modificar o mesmo espaço de endereçamento entre essas operações e quais garantias de sincronização ou recuperação de fault existem. Sem essa análise e reprodução, não afirmar que o TOCTOU ocorre nem que a migração para o helper o eliminou completamente.

## Melhorias de desempenho e manutenção

### 3.4 FAT32 — custo elevado na resolução de colisões de nome curto

**Arquivo:** `src/kernel/fs/fat32/fat32.c`, `fat32_generate_sfn()` (laço na linha 1027) e `fat32_directory_sfn_exists()` (linha 868).

O gerador ainda permite até 1.000.000 de tentativas; cada candidato pode exigir uma nova varredura do diretório. Isso pode tornar a criação lenta em diretórios com muitas colisões. Não foi medido um travamento nesta revisão.

**Próximo passo:** medir um caso com muitas colisões e definir uma estratégia ou limite justificável, com erro diagnosticável ao esgotar as tentativas. Reduzir arbitrariamente o limite pode rejeitar nomes que hoje seriam aceitos.

### 2.6 mosh — centralizar concatenação limitada no autocompletar

**Arquivo:** `app/mosh/mosh.c`, linhas 3655, 3801, 3829 e 3844.

Os quatro usos de `strcat()` continuam presentes, mas todos têm checagem prévia de capacidade. A leitura desses pontos não confirmou overflow atual. Centralizar a concatenação em um helper que receba a capacidade reduziria a duplicação dessas checagens; tratar como manutenção, não como vulnerabilidade de alta prioridade.

### Outras melhorias sem urgência

- `qsort()` em `user/libc/stdlib.c:1882` usa seleção com custo O(n²). Avaliar uma implementação mais eficiente quando houver demanda de desempenho; o nome da API não obriga o uso de quicksort.
- Parsing de argumentos e tratamento de I/O repetidos nos pequenos aplicativos podem ser centralizados quando esses trechos forem modificados.
- Funções longas em `fat32.c` e `mosh.c` podem ser divididas conforme forem tocadas por correções concretas.
- Melhorar diagnósticos de falha onde houver um caso reproduzível. Evitar refatoração ampla apenas para uniformizar mensagens.

## Fora das prioridades atuais

### 2.4 Adiado — permissões de `kill()` dependem do suporte a múltiplos usuários

**Arquivo:** `src/kernel/syscall/syscall.c`, `syscall_kill_handler()`.

Processos do usuário podem sinalizar outros processos do usuário sem checagem de dono; o processo do kernel é protegido. No modelo de usuário único, atribuir o mesmo UID a todos não mudaria esse comportamento nem isolaria aplicações entre si.

**Decisão de 2026-12-07:** suporte a múltiplos usuários é uma feature *nice to have*, adiada e sem prazo. O item fica vinculado ao [roadmap de múltiplos usuários](road/road_to_multiuser.md). Definir identidades, herança de credenciais e autorização de sinais em conjunto somente após priorização explícita dessa feature. Uma proteção especial para processos essenciais, como `init`, é uma decisão independente.

## Ordem de trabalho

1. Corrigir e testar **N1**, o tratamento de falhas de DMA no AHCI.
2. Validar as hipóteses **N2** e **2.5** antes de classificá-las como bugs e implementar mudanças.
3. Medir o custo de colisões FAT32 (**3.4**); tratar **2.6** e as demais melhorias de manutenção de forma incremental.
4. Manter **2.4** fora da fila atual, junto com o suporte a múltiplos usuários.
