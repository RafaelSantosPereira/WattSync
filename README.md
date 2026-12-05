# WattSync

**Sistema de Simulação e Monitorização de Parques de Postos de Carregamento de Veículos Elétricos**

Trabalho Prático de **Sistemas Operativos (2026/2027)** — Licenciatura em Engenharia Informática, Universidade Politécnica de Santarém.

Implementado em **C (C11 / POSIX.1-2008)** para **Linux**, demonstrando gestão de processos (`fork`, `waitpid`), Comunicação Entre Processos via **Named Pipes (FIFOs)**, **Memória Partilhada POSIX** com sincronização robusta inter-processos, e **multiplexagem de I/O não bloqueante com `select()`**.

---

## Índice

1. [Arquitetura do Sistema](#arquitetura-do-sistema)
2. [Estrutura do Projeto e Separação de Responsabilidades](#estrutura-do-projeto-e-separação-de-responsabilidades)
3. [Decisões Técnicas de Implementação](#decisões-técnicas-de-implementação)
4. [Compilação](#compilação)
5. [Utilização](#utilização)
6. [Testes e Validação](#testes-e-validação)

---

## Arquitetura do Sistema

O sistema é composto por dois executáveis independentes destinados a correr em terminais distintos:

- **`gestor_energia`** (*servidor de monitorização*): cria os Named Pipes `/tmp/pipe_carregamento` e `/tmp/pipe_alertas`, monitoriza ambos simultaneamente sem bloqueio através de `select()`, calcula a energia total acumulada (segundo o fator de tempo simulado) e a potência instantânea agregada, destaca alertas de manutenção e remove os FIFOs (`unlink()`) ao terminar.
- **`simulador_postos_carregamento`** (*simulador do parque*): valida o argumento `<N>`, inicializa uma região de Memória Partilhada POSIX, cria `N` processos filhos (`fork()`) que simulam postos independentes de carregamento de carros elétricos, coordena o protocolo de alerta por eleição de irmão, recolhe todos os filhos com `waitpid()` e liberta a memória partilhada (`shm_unlink()`).

```mermaid
flowchart LR
    subgraph Sim["simulador_postos_carregamento (Terminal 2)"]
        PAI["Processo Pai<br/>fork(), waitpid(), SHM"]
        P1["Posto Filho 1<br/>station_worker"]
        P2["Posto Filho 2<br/>station_worker"]
        PN["Posto Filho N<br/>station_worker"]
        SHM[("Memória Partilhada POSIX<br/>Estados + Mutex/Condvar + Fila de Eventos")]
        PAI -->|cria & recolhe| P1 & P2 & PN
        P1 & P2 & PN <-->|PTHREAD_PROCESS_SHARED| SHM
    end

    DADOS[("/tmp/pipe_carregamento<br/>PowerMessage (inteiros binários)")]
    ALERTAS[("/tmp/pipe_alertas<br/>Strings terminadas em \\n")]

    P1 & P2 & PN -->|"Telemetria regular (kW)"| DADOS
    P1 -.->|"Apenas Irmão Eleito<br/>(Ativo + menor PID != origem)"| ALERTAS

    subgraph Mgr["gestor_energia (Terminal 1)"]
        SEL["Loop select()<br/>Não bloqueante"]
        ET["EnergyTracker<br/>Integração kWh + Potência ativa"]
        CLI["Consola<br/>[DADOS] e [ALERTA]"]
        SEL --> ET --> CLI
        SEL --> CLI
    end

    DADOS --> SEL
    ALERTAS --> SEL
```

---

## Estrutura do Projeto e Separação de Responsabilidades

O código segue princípios de **Clean Code** e **separação de responsabilidades** em camadas bem definidas:

```text
WattSync/
├── Makefile                                  # Compilação estrita (-Wall -Wextra -Werror -Wpedantic -Wconversion)
├── README.md                                 # Documentação técnica e guia de execução
├── include/                                  # Contratos públicos entre módulos
│   ├── common.h                              # Constantes globais, caminhos dos FIFOs e parâmetros de simulação
│   ├── protocol.h                            # Protocolo IPC (PowerMessage e formatos de alerta + _Static_assert)
│   ├── cli_config.h                          # Contrato de parsing e validação CLI
│   ├── ipc_fifo.h                            # Contrato da camada de I/O sobre Named Pipes
│   ├── energy_tracker.h                      # Contrato do domínio energético do gestor
│   ├── shared_state.h                        # Contrato da Memória Partilhada POSIX e algoritmo de eleição
│   └── station_worker.h                      # Contrato do ciclo de vida dos processos filhos
├── src/
│   ├── common/
│   │   ├── cli_config.c                      # Validação rigorosa de argumentos com strtol/strtod
│   │   └── ipc_fifo.c                        # Gestão de FIFOs, escritas atómicas e buffers de reconstrução
│   ├── manager/
│   │   ├── energy_tracker.c                  # Lógica pura de integração energética e agregação de potência
│   │   └── gestor_energia.c                  # Servidor central: sinais, criação/limpeza de FIFOs e loop select()
│   └── simulator/
│       ├── shared_state.c                    # shm_open/mmap, mutex robusto, condvar e eleição atómica do irmão
│       ├── station_worker.c                  # Comportamento cíclico do posto: carregamento, sleep(45) e alertas
│       └── simulador_postos_carregamento.c   # Orquestração do pai: validação N, fork(), barreira e waitpid()
└── tests/
    ├── test_unit.c                           # Testes unitários (fórmulas físicas, eleição e validação CLI)
    └── test_integration.sh                   # Teste de integração end-to-end com processos reais e verificação de limpeza
```

---

## Decisões Técnicas de Implementação

### 1. Tempo Simulado e Integração de Energia
O parâmetro de correspondência temporal é modelado como um fator adimensional `time_scale` (`horas_simuladas / horas_reais`), configurável por linha de comandos com `-t <fator>`:
- **1 hora real = 24 horas simuladas** → `-t 24`
- **1 minuto real = 24 horas simuladas** → `-t 1440` *(valor por omissão, pois `24 × 60 = 1440`, permitindo observar rapidamente sessões completas de carregamento e acumulação energética)*

A energia fornecida em cada leitura é integrada pela fórmula física especificada:

$$\Delta E_{\text{kWh}} = P_{\text{kW}} \times \left(\frac{\Delta t_{\text{real, ms}}}{3\,600\,000}\right) \times \text{time\_scale}$$

**Verificação com o exemplo do enunciado:** para `time_scale = 1440` (`24 h_sim / min_real`), `100 kW` durante `1 min` (`60 000 ms`):
`100 × (60 000 / 3 600 000) × 1440 = 100 × (1/60) × 1440 = 2400 kWh_simulados`.

A formatação em `energy_tracker.c` adapta automaticamente a unidade entre `kWh`, `MWh` e `GWh`.

---

### 2. Protocolo IPC nos Named Pipes e Atomicidade (`<= PIPE_BUF`)
- **Canal de Dados (`/tmp/pipe_carregamento`)**: cada posto envia uma estrutura binária composta apenas por inteiros (`PowerMessage`, 12 bytes):
  ```c
  typedef struct {
      pid_t station_pid; /* PID do posto emissor */
      int power_kw;      /* Potência em kW (>0 em carga; 0 inativo/manutenção) */
      int duration_ms;   /* Duração real (ms) deste intervalo regular */
  } PowerMessage;
  ```
  **Justificação:** enviar apenas um `int` anónimo impediria o `gestor_energia` de saber com rigor qual posto iniciou, alterou ou interrompeu o fornecimento ao calcular a **potência instantânea total** agregada de múltiplos processos concorrentes. Como `sizeof(PowerMessage) == 12 <= PIPE_BUF` (verificado em compilação via `_Static_assert`), o kernel garante escritas **atómicas** sem intercalação de bytes entre processos.
- **Canal de Alertas (`/tmp/pipe_alertas`)**: mensagens textuais terminadas por `\n` (máx. 256 bytes `<= PIPE_BUF`), seguindo exatamente os modelos:
  - `Aviso: O posto [PID] entrou em manutenção.`
  - `Aviso: O posto [PID] terminou a manutenção.`
- **Buffers de Reconstrução**: no lado servidor, `PowerStreamBuffer` e `AlertLineBuffer` reconstroem cada mensagem binária e cada linha `\n` independentemente do número de bytes devolvido por `read()`, impedindo que dois alertas chegados em rajada sejam fundidos numa só linha.

---

### 3. Multiplexagem de I/O com `select()` sem Busy-Loop de EOF
A abertura ingénua de um FIFO em `O_RDONLY | O_NONBLOCK` faz com que `select()` devolva imediatamente pronto com `EOF` (`read() == 0`) sempre que não existem escritores ligados, provocando 100% de uso de CPU. Por outro lado, abrir em modo bloqueante `O_RDONLY` bloquearia o servidor antes mesmo de abrir o segundo FIFO.

**Solução POSIX adotada (`ipc_fifo.c`):**
1. O servidor abre cada FIFO primeiro com `open(path, O_RDONLY | O_NONBLOCK)`;
2. Em seguida abre um descritor auxiliar com `open(path, O_WRONLY | O_NONBLOCK)` (que nunca bloqueia porque a ponta de leitura já está aberta).

Desta forma, o servidor entra de imediato no loop `select()`, consome **0% de CPU em repouso**, reage instantaneamente a dados ou alertas em qualquer um dos canais e suporta múltiplos arranques/paragens do simulador sem reiniciar o gestor.

---

### 4. Memória Partilhada POSIX e Protocolo de Eleição de Irmãos
A tabela de estados dos postos (`PID` e `StationState`) é armazenada em Memória Partilhada POSIX (`shm_open` + `ftruncate` + `mmap(MAP_SHARED)`), herdada por todos os processos filhos após `fork()`, com os seguintes mecanismos de sincronização:

- **Mutex Robusto Inter-Processos** (`PTHREAD_PROCESS_SHARED` + `PTHREAD_MUTEX_ROBUST`): protege todas as leituras/escritas na SHM. Se um processo filho morrer abruptamente (`SIGKILL`) dentro da secção crítica, o processo seguinte deteta `EOWNERDEAD` e restaura a consistência via `pthread_mutex_consistent()`, evitando deadlocks.
- **Variável de Condição (`CLOCK_MONOTONIC`)**: sempre que um posto muda de estado, chama `pthread_cond_broadcast()`. Os irmãos ativos aguardam o próximo tick de envio de potência em `pthread_cond_timedwait()`, pelo que o irmão eleito desperta em **microssegundos** para reportar o alerta sem polling nem latência.
- **Barreira de Arranque (`all_spawned`)**: os filhos aguardam que o pai registe todos os `N` PIDs antes de iniciarem o ciclo, eliminando condições de corrida no arranque.
- **Fila Partilhada de Eventos e Eleição Atómica**:
  - Ao entrar ou sair de manutenção, o posto atualiza o seu estado na SHM e regista um evento pendente (`target_pid`, `ENTER`/`EXIT`) sem enviar nada ao FIFO;
  - A função `shared_state_find_elected_reporter(shm, target_pid)` escolhe o processo que cumpre cumulativamente:
    1. `state == STATION_STATE_ACTIVE`;
    2. `pid != target_pid` *(garante que, mesmo quando o posto de menor PID global termina a manutenção e volta a ficar ativo, nunca reporta a sua própria saída — o segundo menor PID ativo é eleito)*;
    3. Possui o menor PID entre todos os irmãos elegíveis.
  - O irmão eleito reclama e remove atomicamente o evento dentro do mutex e executa a escrita no FIFO **fora da secção crítica**.
  - Se o irmão eleito entrar em manutenção ou terminar antes de reclamar o evento, o evento permanece na fila e é imediatamente reclamado pelo novo irmão ativo de menor PID (*failover* automático, sem perdas nem duplicações).

---

### 5. Simulação de Carregamento, Manutenção (`sleep(45)`), Sinais e Limpeza
- **Perfis de Carregamento Realistas**: cada posto escolhe aleatoriamente a potência de uma lista de carregadores EV reais (`7, 11, 22, 50, 100, 150, 250, 350 kW`), mantendo-a constante em intervalos regulares de 1 segundo durante toda a duração simulada aleatória (entre 30 e 240 minutos simulados). Cada processo filho inicializa o seu próprio gerador pseudo-aleatório com `CLOCK_MONOTONIC`, `getpid()` e o seu índice, evitando sequências repetidas pós-`fork()`.
- **Manutenção**: implementada com `sleep(45)` (duração configurável via `-m` apenas para testes). Durante os 45 segundos o posto não carrega veículos nem envia alertas.
- **Gestão de Sinais (`sigaction` sem `SA_RESTART`)**:
  - No `gestor_energia`: `SIGINT`/`SIGTERM` interrompem `select()`, imprimem o resumo da sessão, fecham os descritores e removem os Named Pipes via `unlink()`.
  - No `simulador_postos_carregamento`: `SIGPIPE` é ignorado para detetar desconexão do gestor via `errno == EPIPE`; em `SIGINT`/`SIGTERM` ou `EPIPE`, o pai sinaliza encerramento global na SHM, envia `SIGTERM` a filhos ainda ativos (interrompendo imediatamente qualquer `sleep(45)`), colhe todos os filhos com `waitpid()` (zero zombies) e remove a memória partilhada com `shm_unlink()`.
- **Qualidade de Código**: todas as chamadas de sistema (`fork`, `mkfifo`, `open`, `read`, `write`, `close`, `unlink`, `select`, `shm_open`, `ftruncate`, `mmap`, `munmap`, `shm_unlink`, `sigaction`, `waitpid`, `clock_gettime`, `pthread_*`) têm o valor de retorno verificado e tratado.

---

## Compilação

Requisitos: Linux com `gcc` (suporte C11) e `make`.

```bash
# Compilação padrão (gera ./gestor_energia e ./simulador_postos_carregamento)
make

# Compilação de depuração com AddressSanitizer e UndefinedBehaviorSanitizer
make clean && make DEBUG=1

# Limpeza de binários e ficheiros objeto
make clean
```

---

## Utilização

Abra **dois terminais** na raiz do repositório:

### Terminal 1 — Iniciar o Gestor de Energia
```bash
# Modo por omissão (1 min real = 24h simuladas, fator 1440)
./gestor_energia

# Opcional: configurar fator de tempo (ex.: 1 hora real = 24h simuladas)
./gestor_energia -t 24
```

### Terminal 2 — Iniciar o Simulador de Postos
```bash
# Criar 3 postos de carregamento (manutenção de 45s por omissão)
./simulador_postos_carregamento 3

# Opcional: ajustar fator de tempo (deve coincidir com o gestor_energia)
./simulador_postos_carregamento 3 -t 24

# Consultar todas as opções disponíveis
./gestor_energia --help
./simulador_postos_carregamento --help
```

### Exemplo de Saída (`gestor_energia`)
```text
[GESTOR] Monitorização iniciada (PID 14200 | Fator tempo: 1440.00x | 1 min real = 24.00 h simuladas)
[GESTOR] A aguardar dados em '/tmp/pipe_carregamento' e alertas em '/tmp/pipe_alertas' (CTRL+C para terminar)...
[DADOS] Energia total fornecida: 60.00 kWh | [DADOS] Potência a ser fornecida: 150 kW
[DADOS] Energia total fornecida: 160.00 kWh | [DADOS] Potência a ser fornecida: 400 kW
[ALERTA] Aviso: O posto 14215 entrou em manutenção.
[DADOS] Energia total fornecida: 220.00 kWh | [DADOS] Potência a ser fornecida: 150 kW
[ALERTA] Aviso: O posto 14215 terminou a manutenção.
```

Para encerrar, pressione **`CTRL+C`** em cada terminal: o simulador aguarda todos os processos filhos e liberta a memória partilhada, e o gestor remove automaticamente `/tmp/pipe_carregamento` e `/tmp/pipe_alertas`.

---

## Testes e Validação

O projeto inclui testes unitários em C e um teste automatizado de integração end-to-end:

```bash
# Executar todos os testes (unitários + integração)
make test

# Executar separadamente
make test-unit
make test-integration

# Executar toda a suite sob AddressSanitizer + UndefinedBehaviorSanitizer
make clean && make DEBUG=1 test
```

Os testes verificam automaticamente:
- Exatidão dos cálculos de energia simulada para ambos os exemplos do enunciado (`2 kW × 3 h = 6 kWh` e `100 kW × 1 min × 24 h_sim/min = 2400 kWh`);
- Protocolo completo de eleição (incluindo o caso limite em que o menor PID sai de manutenção e failover após término do eleito);
- Validação de argumentos CLI;
- Execução concorrente real entre `gestor_energia` e `simulador_postos_carregamento`, ausência de auto-reportes, encerramento por `SIGINT` e `EPIPE`, e remoção completa de `/tmp/pipe_*` e `/dev/shm/wattsync_park_*`.
