/**
 * @file shared_state.h
 * @brief Gestão da Memória Partilhada POSIX e do Protocolo de Eleição de Irmãos.
 *
 * Armazena o estado sincronizado de todos os postos (PID e Estado: Ativo ou
 * Manutenção), bem como uma fila protegida de eventos pendentes de manutenção.
 * A sincronização entre processos utiliza `pthread_mutex_t` (`PTHREAD_PROCESS_SHARED`
 * + `PTHREAD_MUTEX_ROBUST`) e `pthread_cond_t` (`CLOCK_MONOTONIC`).
 */

#ifndef WATTSYNC_SHARED_STATE_H
#define WATTSYNC_SHARED_STATE_H

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>
#include <time.h>

#include "common.h"

#define MAX_PENDING_EVENTS 256

/**
 * @brief Estado operacional de um posto de carregamento na Memória Partilhada.
 */
typedef enum {
    STATION_STATE_INIT = 0,    /**< Processo ainda em arranque inicial. */
    STATION_STATE_ACTIVE,      /**< Posto operacional (elegível para carregar e reportar). */
    STATION_STATE_MAINTENANCE, /**< Posto em manutenção (sleep 45s, não carrega nem reporta). */
    STATION_STATE_TERMINATED   /**< Processo filho já terminou. */
} StationState;

/**
 * @brief Tipo de transição de manutenção a reportar ao `gestor_energia`.
 */
typedef enum {
    MAINT_EVENT_ENTER = 1, /**< Posto entrou em manutenção. */
    MAINT_EVENT_EXIT  = 2  /**< Posto terminou a manutenção. */
} MaintenanceEventType;

/**
 * @brief Registo individual de um posto na tabela partilhada.
 */
typedef struct {
    pid_t pid;
    StationState state;
} StationRecord;

/**
 * @brief Evento de manutenção aguardando reclamação pelo irmão eleito.
 */
typedef struct {
    pid_t target_pid;
    MaintenanceEventType type;
} PendingMaintenanceEvent;

/**
 * @brief Estrutura mapeada em Memória Partilhada POSIX (`mmap(MAP_SHARED)`).
 */
typedef struct {
    pthread_mutex_t mutex; /**< Mutex inter-processos robusto (PTHREAD_MUTEX_ROBUST). */
    pthread_cond_t cond;   /**< Condvar inter-processos (CLOCK_MONOTONIC) para despertar imediato. */

    int total_stations;    /**< Número N de postos criados pelo pai. */
    bool all_spawned;      /**< Barreira de arranque: true quando todos os N filhos foram registados. */
    bool shutdown_requested; /**< Flag cooperativa de encerramento do simulador. */

    StationRecord stations[MAX_STATIONS];

    size_t pending_count;
    PendingMaintenanceEvent pending_events[MAX_PENDING_EVENTS];
} SharedParkState;

/**
 * @brief Cria e inicializa a região de Memória Partilhada POSIX para N postos.
 *
 * @param shm_name    Nome do objeto em `/dev/shm` (ex.: `/wattsync_park_1234`).
 * @param num_stations Número de postos N (1..MAX_STATIONS).
 * @return Ponteiro para `SharedParkState` mapeado, ou NULL em caso de erro.
 */
SharedParkState *shared_state_create(const char *shm_name, int num_stations);

/**
 * @brief Inicializa um bloco `SharedParkState` já alocado em memória (usado internamente e em testes).
 */
int shared_state_init_in_place(SharedParkState *shm, int num_stations);

/**
 * @brief Destrói os primitivos de sincronização (`mutex` e `cond`) sem desmapear.
 */
void shared_state_destroy_sync(SharedParkState *shm);

/**
 * @brief Desmapeia a memória partilhada no processo filho (sem destruir nem remover).
 */
void shared_state_detach(SharedParkState *shm);

/**
 * @brief Destrói primitivos, desmapeia e remove o objeto de memória partilhada (`shm_unlink`).
 *
 * Deve ser chamado apenas pelo processo pai após todos os filhos terminarem (`waitpid`).
 */
void shared_state_destroy(SharedParkState *shm, const char *shm_name);

/**
 * @brief Regista o PID e o estado inicial de um filho no índice `index`.
 */
int shared_state_register_station(SharedParkState *shm, int index, pid_t pid);

/**
 * @brief Sinaliza que todos os N filhos foram criados e desbloqueia a barreira de arranque.
 */
int shared_state_mark_all_spawned(SharedParkState *shm);

/**
 * @brief Bloqueia o processo filho até o pai registar todos os N irmãos (ou pedir encerramento).
 */
int shared_state_wait_all_spawned(SharedParkState *shm);

/**
 * @brief Atualiza o estado de um posto e, se aplicável, enfileira um evento de manutenção.
 *
 * Acorda imediatamente os irmãos ativos via `pthread_cond_broadcast()`.
 *
 * @param shm         Memória partilhada.
 * @param index       Índice do posto na tabela.
 * @param new_state   Novo estado (`ACTIVE`, `MAINTENANCE` ou `TERMINATED`).
 * @param enqueue_evt Se true, adiciona o evento correspondente à fila pendente.
 * @param event_type  Tipo de evento (`MAINT_EVENT_ENTER` ou `MAINT_EVENT_EXIT`).
 */
int shared_state_transition(SharedParkState *shm,
                            int index,
                            StationState new_state,
                            bool enqueue_evt,
                            MaintenanceEventType event_type);

/**
 * @brief Marca um posto como terminado pelo seu PID (usado pelo pai ao colher filhos no `waitpid`).
 */
int shared_state_mark_terminated_by_pid(SharedParkState *shm, pid_t pid);

/**
 * @brief Sinaliza encerramento global a todos os postos e acorda quem espera na condvar.
 */
int shared_state_request_shutdown(SharedParkState *shm);

/**
 * @brief Verifica se foi pedido encerramento global.
 */
bool shared_state_is_shutdown(SharedParkState *shm);

/**
 * @brief Determina o PID do irmão eleito para reportar um evento do posto `target_pid`.
 *
 * Regra do protocolo:
 *  - NÃO pode ser `target_pid` (o posto que sofreu a alteração nunca se auto-reporta);
 *  - Tem de estar em `STATION_STATE_ACTIVE`;
 *  - Tem de possuir o menor PID entre todos os irmãos elegíveis.
 *
 * Nota: Deve ser chamada com `shm->mutex` adquirido (ou usada via wrapper seguro).
 *
 * @return PID do irmão eleito, ou -1 se não existir nenhum irmão ativo elegível.
 */
pid_t shared_state_find_elected_reporter(const SharedParkState *shm, pid_t target_pid);

/**
 * @brief Reclama atomicamente todos os eventos pendentes para os quais `my_pid` é o irmão eleito.
 *
 * Os eventos reclamados são removidos da fila partilhada sob proteção do mutex e
 * copiados para `out_events`, permitindo efetuar I/O no FIFO fora da secção crítica.
 *
 * @param shm        Memória partilhada.
 * @param my_pid     PID do posto chamador.
 * @param out_events Vetor de saída.
 * @param max_out    Capacidade máxima do vetor de saída.
 * @return Número de eventos reclamados (>= 0), ou -1 em caso de erro de sincronização.
 */
int shared_state_claim_elected_events(SharedParkState *shm,
                                      pid_t my_pid,
                                      PendingMaintenanceEvent *out_events,
                                      size_t max_out);

/**
 * @brief Espera até ao instante `deadline` (`CLOCK_MONOTONIC`) ou até surgir um evento
 *        reclamável por `my_pid` ou um pedido de encerramento.
 *
 * Permite ao posto ativo reagir em microssegundos a falhas de irmãos sem busy-wait
 * enquanto aguarda pelo próximo tick de envio de potência.
 */
int shared_state_wait_until(SharedParkState *shm,
                            pid_t my_pid,
                            const struct timespec *deadline);

#endif /* WATTSYNC_SHARED_STATE_H */
