# Relatório de Revisão de Código — meniOS

Atualizado em 2026-12-07 durante o ciclo de correção e validação das pendências.

Este documento lista pendências atuais. Itens já resolvidos e alegações que não se sustentaram na leitura do código foram removidos; o histórico está disponível no Git. Os identificadores antigos foram preservados nas pendências para manter as referências. Achados novos usam o prefixo **N** e não representam o problema original ainda aberto.

**Prioridade:** memória, integridade de dados e estabilidade. Suporte a múltiplos usuários permanece opcional, adiado e sem prazo.

As hipóteses ainda não reproduzidas estão identificadas como investigação. Evidências e validação dos itens retirados ficam registradas nos respectivos commits e testes de regressão.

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

1. Medir o custo de colisões FAT32 (**3.4**); tratar **2.6** e as demais melhorias de manutenção de forma incremental.
2. Manter **2.4** fora da fila atual, junto com o suporte a múltiplos usuários.
