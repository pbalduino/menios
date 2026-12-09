# Relatório de Revisão de Código — meniOS

Atualizado em 2026-12-09 após a revisão das issues com a label `bug`.

Este documento lista pendências atuais. Itens já resolvidos e alegações que não se sustentaram na leitura do código foram removidos; o histórico está disponível no Git. Os identificadores antigos foram preservados nas pendências para manter as referências. Achados novos usam o prefixo **N** e não representam o problema original ainda aberto.

**Prioridade:** memória, integridade de dados e estabilidade. Suporte a múltiplos usuários permanece opcional, adiado e sem prazo.

Evidências e validação dos itens retirados ficam registradas nos respectivos commits e testes de regressão. A análise de concorrência da cópia para usuário foi registrada em [memória e espaços de endereçamento](architecture/mem.md#user-copy-concurrency-reviewed-2026-12-07).

## Melhorias condicionais, sem urgência

- `qsort()` em `user/libc/stdlib.c:1882` usa seleção com custo O(n²). Avaliar uma implementação mais eficiente quando houver demanda de desempenho; o nome da API não obriga o uso de quicksort.
- Parsing de argumentos e tratamento de I/O repetidos nos pequenos aplicativos podem ser centralizados quando esses trechos forem modificados.
- Funções longas em `fat32.c` e `mosh.c` podem ser divididas conforme forem tocadas por correções concretas.
- Melhorar diagnósticos de falha onde houver um caso reproduzível. Evitar refatoração ampla apenas para uniformizar mensagens.

## Fora das prioridades atuais

### 2.4 Adiado — permissões de `kill()` dependem do suporte a múltiplos usuários

**Arquivo:** `src/kernel/syscall/syscall.c`, `syscall_kill_handler()`.

Processos do usuário podem sinalizar outros processos do usuário sem checagem de dono; o processo do kernel é protegido. No modelo de usuário único, atribuir o mesmo UID a todos não mudaria esse comportamento nem isolaria aplicações entre si.

**Decisão de 2026-12-07:** suporte a múltiplos usuários é uma feature *nice to have*, adiada e sem prazo. O item fica vinculado ao [roadmap de múltiplos usuários](road/road_to_multiuser.md). Definir identidades, herança de credenciais e autorização de sinais em conjunto somente após priorização explícita dessa feature. Uma proteção especial para processos essenciais, como `init`, é uma decisão independente.

## Situação da rodada

Não restam correções confirmadas e acionáveis desta revisão na fila atual. As oportunidades acima dependem de demanda de desempenho ou de alterações futuras nos respectivos trechos. O item 2.4 continua adiado.

**Validação final:** `make test` concluiu com sucesso, incluindo 8 testes de DMA AHCI, 18 de FAT32 e 33 de edição de linha do shell. A imagem compilou no Docker. No QEMU, o disco SATA foi reconhecido, a raiz FAT32 foi montada e a execução chegou ao primeiro despacho de processos; a chegada ao shell não foi confirmada. Falhas físicas de DMA foram simuladas nos testes, não reproduzidas em hardware real.

**Validação adicional da issue #428:** `make build` e `make test` concluíram com sucesso; foram 350 resultados Unity PASS, zero falhas e dois testes ignorados (verificação de frame de sinal exige kernel real; o host rejeitou uma grande extensão de `sbrk`). Após corrigir o reconhecimento do timer e a preservação de contexto, quatro boots da imagem padrão no QEMU (dois com 1 CPU e dois com 2 CPUs configuradas) chegaram ao Mosh. Teclado, `ps`, comandos repetidos e pipeline responderam sem exceções; o LAPIC não manteve o timer preso em serviço. Isso confirma agora a chegada ao shell, sem estabelecer suporte a SMP ou validação em hardware físico. Os detalhes estão em [arquitetura do scheduler](architecture/scheduler.md#timer-acknowledgement-and-stack-ownership).

**Comportamento em falhas AHCI:** a porta deixa de aceitar transferências após falha de comando. Se não for possível confirmar a parada dos motores de DMA, os buffers permanecem alocados para evitar acesso a memória reutilizada. Não foi implementada recuperação automática do controlador.

## Validação integrada posterior — 2026-12-09

A rodada das issues #321, #349 e #447–#454 foi concluída. O épico
[#446](https://github.com/pbalduino/menios/issues/446) reúne as correções de
sincronização, cache e trabalho adiado de ACPI, seus commits e evidências.
As validações datadas acima permanecem como histórico de suas respectivas rodadas.

`make test` terminou com 531 testes Unity, zero falhas e duas exclusões já
existentes, além dos testes independentes de scanf. Os alvos específicos passaram
com 24 testes de scheduler (incluindo o caso adicional de cache sob falta de
memória), 11 de cache, seis de workqueue e um de saída de exceções.

No QEMU, passaram os 34 checks de memória, os testes interativos de shell e
arquivos e o desligamento por evento SCI processado pelo worker. A imagem
compilada com GCC 16.2.1 nativo do Arch Linux também passou nos 34 checks de
memória. Os comandos e limites dessas verificações estão em
[validação do shell](shell_validation.md#integrated-validation-2026-12-09).
