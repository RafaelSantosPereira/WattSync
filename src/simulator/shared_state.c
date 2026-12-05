/**
 * @file shared_state.c
 * @brief Implementação da Memória Partilhada POSIX e do protocolo de eleição de irmãos.
 *
 * Decisões técnicas:
 *  - Utiliza `shm_open()` + `ftruncate()` + `mmap(MAP_SHARED)` para que todos os
 *    processos filhos herdem exatamente a mesma região física após `fork()`.
 *  - Protege a tabela de estados e a fila de eventos com um `pthread_mutex_t`
 *    configurado com `PTHREAD_PROCESS_SHARED` e `PTHREAD_MUTEX_ROBUST`: caso um
 *    filho termine abruptamente (`SIGKILL`) dentro da secção crítica, o próximo
 *    processo recupera o mutex via `EOWNERDEAD` + `pthread_mutex_consistent()`.
 *  - Utiliza `pthread_cond_t` (`PTHREAD_PROCESS_SHARED` + `CLOCK_MONOTONIC`) para
 *    notificar imediatamente os irmãos ativos de qualquer transição de manutenção,
 *    eliminando polling intensivo e reduzindo a latência dos alertas a microssegundos.
 *  - O algoritmo de eleição cumpre rigorosamente as duas regras do enunciado:
 *      1. O posto que sofreu a transição (`target_pid`) NUNCA reporta o seu próprio
 *         evento (mesmo quando tem o menor PID global ao sair de manutenção);
 *      2. Entre todos os irmãos em `STATION_STATE_ACTIVE` com `pid != target_pid`,
 *         apenas o de menor PID reclama e remove atomicamente o evento da fila.
 */

#include "shared_state.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

/**
 * @brief Adquire o mutex partilhado recuperando automaticamente de `EOWNERDEAD`.
 */
static int shm_lock(SharedParkState *shm) {
    int rc = pthread_mutex_lock(&shm->mutex);
    if (rc == EOWNERDEAD) {
        /* Um processo detentor do lock morreu inesperadamente: restaurar consistência */
        int cons_rc = pthread_mutex_consistent(&shm->mutex);
        if (cons_rc != 0) {
            errno = cons_rc;
            return -1;
        }
        return 0;
    }
    if (rc != 0) {
        errno = rc;
        return -1;
    }
    return 0;
}

/**
 * @brief Liberta o mutex partilhado.
 */
static void shm_unlock(SharedParkState *shm) {
    int rc = pthread_mutex_unlock(&shm->mutex);
    if (rc != 0) {
        fprintf(stderr, "Aviso: falha em pthread_mutex_unlock: %s\n", strerror(rc));
    }
}

/**
 * @brief Verifica se `pid` se encontra atualmente em `STATION_STATE_ACTIVE` (com mutex adquirido).
 */
static bool is_pid_active_locked(const SharedParkState *shm, pid_t pid) {
    int i;

    for (i = 0; i < shm->total_stations; i++) {
        if (shm->stations[i].pid == pid) {
            return shm->stations[i].state == STATION_STATE_ACTIVE;
        }
    }
    return false;
}

/**
 * @brief Verifica se existe algum evento pendente cujo irmão eleito seja `my_pid`.
 */
static bool has_claimable_event_locked(const SharedParkState *shm, pid_t my_pid) {
    size_t i;

    if (!is_pid_active_locked(shm, my_pid)) {
        return false;
    }

    for (i = 0; i < shm->pending_count; i++) {
        pid_t elected = shared_state_find_elected_reporter(shm, shm->pending_events[i].target_pid);
        if (elected == my_pid) {
            return true;
        }
    }
    return false;
}

int shared_state_init_in_place(SharedParkState *shm, int num_stations) {
    pthread_mutexattr_t mattr;
    pthread_condattr_t cattr;
    int rc;

    if (shm == NULL || num_stations < MIN_STATIONS || num_stations > MAX_STATIONS) {
        errno = EINVAL;
        return -1;
    }

    memset(shm, 0, sizeof(*shm));
    shm->total_stations = num_stations;
    shm->all_spawned = false;
    shm->shutdown_requested = false;

    /* Inicialização dos atributos do mutex inter-processos robusto */
    rc = pthread_mutexattr_init(&mattr);
    if (rc != 0) {
        errno = rc;
        return -1;
    }

    rc = pthread_mutexattr_setpshared(&mattr, PTHREAD_PROCESS_SHARED);
    if (rc == 0) {
        rc = pthread_mutexattr_setrobust(&mattr, PTHREAD_MUTEX_ROBUST);
    }
    if (rc == 0) {
        rc = pthread_mutex_init(&shm->mutex, &mattr);
    }
    (void)pthread_mutexattr_destroy(&mattr);
    if (rc != 0) {
        errno = rc;
        return -1;
    }

    /* Inicialização dos atributos da variável de condição (CLOCK_MONOTONIC) */
    rc = pthread_condattr_init(&cattr);
    if (rc != 0) {
        (void)pthread_mutex_destroy(&shm->mutex);
        errno = rc;
        return -1;
    }

    rc = pthread_condattr_setpshared(&cattr, PTHREAD_PROCESS_SHARED);
    if (rc == 0) {
        rc = pthread_condattr_setclock(&cattr, CLOCK_MONOTONIC);
    }
    if (rc == 0) {
        rc = pthread_cond_init(&shm->cond, &cattr);
    }
    (void)pthread_condattr_destroy(&cattr);
    if (rc != 0) {
        (void)pthread_mutex_destroy(&shm->mutex);
        errno = rc;
        return -1;
    }

    return 0;
}

void shared_state_destroy_sync(SharedParkState *shm) {
    if (shm == NULL) {
        return;
    }

    (void)pthread_cond_destroy(&shm->cond);
    (void)pthread_mutex_destroy(&shm->mutex);
}

SharedParkState *shared_state_create(const char *shm_name, int num_stations) {
    int fd;
    void *mapped;
    SharedParkState *shm;

    if (shm_name == NULL || num_stations < MIN_STATIONS || num_stations > MAX_STATIONS) {
        errno = EINVAL;
        return NULL;
    }

    /* Limpa preventivamente um eventual objeto órfão com o mesmo nome */
    (void)shm_unlink(shm_name);

    fd = shm_open(shm_name, O_CREAT | O_EXCL | O_RDWR, SHM_PERMISSIONS);
    if (fd == -1) {
        perror("shm_open");
        return NULL;
    }

    if (ftruncate(fd, (off_t)sizeof(SharedParkState)) == -1) {
        perror("ftruncate (shm)");
        (void)close(fd);
        (void)shm_unlink(shm_name);
        return NULL;
    }

    mapped = mmap(NULL, sizeof(SharedParkState), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (close(fd) == -1) {
        perror("close (shm fd)");
    }
    if (mapped == MAP_FAILED) {
        perror("mmap (shm)");
        (void)shm_unlink(shm_name);
        return NULL;
    }

    shm = (SharedParkState *)mapped;
    if (shared_state_init_in_place(shm, num_stations) != 0) {
        perror("shared_state_init_in_place");
        (void)munmap(shm, sizeof(SharedParkState));
        (void)shm_unlink(shm_name);
        return NULL;
    }

    return shm;
}

void shared_state_detach(SharedParkState *shm) {
    if (shm == NULL) {
        return;
    }

    if (munmap(shm, sizeof(SharedParkState)) == -1) {
        perror("munmap (shm)");
    }
}

void shared_state_destroy(SharedParkState *shm, const char *shm_name) {
    if (shm != NULL) {
        shared_state_destroy_sync(shm);
        if (munmap(shm, sizeof(SharedParkState)) == -1) {
            perror("munmap (shm)");
        }
    }

    if (shm_name != NULL) {
        if (shm_unlink(shm_name) == -1 && errno != ENOENT) {
            perror("shm_unlink");
        }
    }
}

int shared_state_register_station(SharedParkState *shm, int index, pid_t pid) {
    if (shm == NULL || index < 0 || index >= shm->total_stations || pid <= 0) {
        errno = EINVAL;
        return -1;
    }

    if (shm_lock(shm) != 0) {
        return -1;
    }

    shm->stations[index].pid = pid;
    shm->stations[index].state = STATION_STATE_ACTIVE;

    shm_unlock(shm);
    return 0;
}

int shared_state_mark_all_spawned(SharedParkState *shm) {
    if (shm == NULL) {
        errno = EINVAL;
        return -1;
    }

    if (shm_lock(shm) != 0) {
        return -1;
    }

    shm->all_spawned = true;
    (void)pthread_cond_broadcast(&shm->cond);

    shm_unlock(shm);
    return 0;
}

int shared_state_wait_all_spawned(SharedParkState *shm) {
    if (shm == NULL) {
        errno = EINVAL;
        return -1;
    }

    if (shm_lock(shm) != 0) {
        return -1;
    }

    while (!shm->all_spawned && !shm->shutdown_requested) {
        int rc = pthread_cond_wait(&shm->cond, &shm->mutex);
        if (rc != 0) {
            shm_unlock(shm);
            errno = rc;
            return -1;
        }
    }

    shm_unlock(shm);
    return 0;
}

int shared_state_transition(SharedParkState *shm,
                            int index,
                            StationState new_state,
                            bool enqueue_evt,
                            MaintenanceEventType event_type) {
    if (shm == NULL || index < 0 || index >= shm->total_stations) {
        errno = EINVAL;
        return -1;
    }

    if (shm_lock(shm) != 0) {
        return -1;
    }

    shm->stations[index].state = new_state;

    /* Apenas enfileira se existir mais do que 1 posto (há irmãos possíveis) */
    if (enqueue_evt && shm->total_stations > 1) {
        if (shm->pending_count == MAX_PENDING_EVENTS) {
            /* Proteção defensiva contra saturação: descarta o evento mais antigo */
            memmove(&shm->pending_events[0],
                    &shm->pending_events[1],
                    (MAX_PENDING_EVENTS - 1) * sizeof(PendingMaintenanceEvent));
            shm->pending_count--;
        }

        shm->pending_events[shm->pending_count].target_pid = shm->stations[index].pid;
        shm->pending_events[shm->pending_count].type = event_type;
        shm->pending_count++;
    }

    /* Desperta imediatamente os irmãos ativos para reavaliarem a eleição */
    (void)pthread_cond_broadcast(&shm->cond);

    shm_unlock(shm);
    return 0;
}

int shared_state_mark_terminated_by_pid(SharedParkState *shm, pid_t pid) {
    int i;

    if (shm == NULL || pid <= 0) {
        errno = EINVAL;
        return -1;
    }

    if (shm_lock(shm) != 0) {
        return -1;
    }

    for (i = 0; i < shm->total_stations; i++) {
        if (shm->stations[i].pid == pid) {
            shm->stations[i].state = STATION_STATE_TERMINATED;
            break;
        }
    }
    (void)pthread_cond_broadcast(&shm->cond);

    shm_unlock(shm);
    return 0;
}

int shared_state_request_shutdown(SharedParkState *shm) {
    if (shm == NULL) {
        errno = EINVAL;
        return -1;
    }

    if (shm_lock(shm) != 0) {
        return -1;
    }

    shm->shutdown_requested = true;
    (void)pthread_cond_broadcast(&shm->cond);

    shm_unlock(shm);
    return 0;
}

bool shared_state_is_shutdown(SharedParkState *shm) {
    bool stop;

    if (shm == NULL) {
        return true;
    }

    if (shm_lock(shm) != 0) {
        return true;
    }

    stop = shm->shutdown_requested;
    shm_unlock(shm);
    return stop;
}

pid_t shared_state_find_elected_reporter(const SharedParkState *shm, pid_t target_pid) {
    pid_t lowest_pid = -1;
    int i;

    if (shm == NULL) {
        return -1;
    }

    for (i = 0; i < shm->total_stations; i++) {
        const StationRecord *rec = &shm->stations[i];

        /* Requisito 1: tem de estar no estado Ativo */
        if (rec->state != STATION_STATE_ACTIVE) {
            continue;
        }
        /* Regra de exclusão: o posto que sofreu a alteração nunca se reporta a si próprio */
        if (rec->pid <= 0 || rec->pid == target_pid) {
            continue;
        }
        /* Requisito 2: possui o PID mais baixo entre todos os irmãos ativos elegíveis */
        if (lowest_pid == -1 || rec->pid < lowest_pid) {
            lowest_pid = rec->pid;
        }
    }

    return lowest_pid;
}

int shared_state_claim_elected_events(SharedParkState *shm,
                                      pid_t my_pid,
                                      PendingMaintenanceEvent *out_events,
                                      size_t max_out) {
    size_t claimed = 0;
    size_t keep_idx = 0;
    size_t i;

    if (shm == NULL || out_events == NULL || max_out == 0 || my_pid <= 0) {
        errno = EINVAL;
        return -1;
    }

    if (shm_lock(shm) != 0) {
        return -1;
    }

    /* Apenas um posto atualmente ATIVO pode reclamar e reportar alertas */
    if (is_pid_active_locked(shm, my_pid)) {
        for (i = 0; i < shm->pending_count; i++) {
            PendingMaintenanceEvent ev = shm->pending_events[i];
            pid_t elected = shared_state_find_elected_reporter(shm, ev.target_pid);

            if (elected == my_pid && claimed < max_out) {
                out_events[claimed++] = ev;
            } else {
                shm->pending_events[keep_idx++] = ev;
            }
        }
        shm->pending_count = keep_idx;
    }

    shm_unlock(shm);
    return (int)claimed;
}

int shared_state_wait_until(SharedParkState *shm,
                            pid_t my_pid,
                            const struct timespec *deadline) {
    if (shm == NULL || deadline == NULL || my_pid <= 0) {
        errno = EINVAL;
        return -1;
    }

    if (shm_lock(shm) != 0) {
        return -1;
    }

    while (!shm->shutdown_requested && !has_claimable_event_locked(shm, my_pid)) {
        int rc = pthread_cond_timedwait(&shm->cond, &shm->mutex, deadline);
        if (rc == ETIMEDOUT || rc == EINTR) {
            break;
        }
        if (rc != 0) {
            shm_unlock(shm);
            errno = rc;
            return -1;
        }
    }

    shm_unlock(shm);
    return 0;
}
