/**
 * @file station_worker.c
 * @brief Implementação do comportamento cíclico de cada posto de carregamento (filho).
 *
 * Cada processo filho simula um posto independente:
 *  1. Seleciona aleatoriamente uma potência realista de carregamento de EV (kW)
 *     e uma duração simulada aleatória;
 *  2. Envia periodicamente o mesmo valor de potência (em intervalos regulares de
 *     1 segundo real) para `/tmp/pipe_carregamento` durante todo o carregamento;
 *  3. Enquanto aguarda entre ticks de potência, permanece reativo na variável de
 *     condição da Memória Partilhada para reportar imediatamente qualquer alerta
 *     de manutenção dos irmãos caso seja o processo eleito (Ativo + menor PID);
 *  4. Entre carregamentos, pode aleatoriamente entrar em manutenção durante
 *     exatamente 45 segundos (`sleep(45)`), atualizando o estado na Memória
 *     Partilhada sem carregar veículos e sem enviar o seu próprio alerta.
 */

#include "station_worker.h"

#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "common.h"
#include "ipc_fifo.h"
#include "protocol.h"

/*
 * Lista realista de potências de carregamento de diferentes modelos de carros
 * elétricos em kW (AC doméstico/público 7-22 kW, DC rápido 50-150 kW, DC ultra-rápido 250-350 kW).
 */
static const int EV_POWER_LEVELS_KW[] = { 7, 11, 22, 50, 100, 150, 250, 350 };
static const size_t EV_POWER_LEVELS_COUNT =
    sizeof(EV_POWER_LEVELS_KW) / sizeof(EV_POWER_LEVELS_KW[0]);

#define MAX_CLAIM_BATCH 32

/* Flag async-signal-safe para interromper o posto filho em SIGINT/SIGTERM */
static volatile sig_atomic_t g_worker_stop = 0;

static void handle_worker_signal(int signo) {
    (void)signo;
    g_worker_stop = 1;
}

/**
 * @brief Configura sinais no processo filho: captura SIGINT/SIGTERM e ignora SIGPIPE.
 */
static int install_worker_signals(void) {
    struct sigaction sa;
    struct sigaction sa_ign;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_worker_signal;
    if (sigemptyset(&sa.sa_mask) == -1) {
        perror("sigemptyset");
        return -1;
    }
    sa.sa_flags = 0; /* Sem SA_RESTART para interromper sleep(45) em caso de CTRL+C */

    if (sigaction(SIGINT, &sa, NULL) == -1) {
        perror("sigaction(SIGINT)");
        return -1;
    }
    if (sigaction(SIGTERM, &sa, NULL) == -1) {
        perror("sigaction(SIGTERM)");
        return -1;
    }

    /* Ignora SIGPIPE para tratar desconexão do gestor_energia via errno == EPIPE */
    memset(&sa_ign, 0, sizeof(sa_ign));
    sa_ign.sa_handler = SIG_IGN;
    if (sigemptyset(&sa_ign.sa_mask) == -1) {
        perror("sigemptyset");
        return -1;
    }
    if (sigaction(SIGPIPE, &sa_ign, NULL) == -1) {
        perror("sigaction(SIGPIPE)");
        return -1;
    }

    return 0;
}

/**
 * @brief Semeia o PRNG de forma única por processo filho (evita sequências idênticas pós-fork).
 */
static void seed_worker_rng(int station_index) {
    struct timespec ts;
    unsigned int seed;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) == -1) {
        ts.tv_sec = time(NULL);
        ts.tv_nsec = 0;
    }

    seed = (unsigned int)ts.tv_sec ^
           (unsigned int)ts.tv_nsec ^
           ((unsigned int)getpid() * 2654435761U) ^
           ((unsigned int)(station_index + 1) * 40503U);
    srand(seed);
}

/**
 * @brief Verifica se o worker deve encerrar (sinal local ou pedido global na SHM).
 */
static bool worker_should_stop(SharedParkState *shm) {
    return g_worker_stop != 0 || shared_state_is_shutdown(shm);
}

/**
 * @brief Adiciona `delta_ms` milissegundos a um instante `CLOCK_MONOTONIC`.
 */
static struct timespec timespec_add_ms(const struct timespec *base, int delta_ms) {
    struct timespec result = *base;
    long add_sec = delta_ms / 1000;
    long add_nsec = (long)(delta_ms % 1000) * 1000000L;

    result.tv_sec += add_sec;
    result.tv_nsec += add_nsec;
    if (result.tv_nsec >= 1000000000L) {
        result.tv_sec += 1;
        result.tv_nsec -= 1000000000L;
    }
    return result;
}

/**
 * @brief Devolve true se o instante `now` já atingiu ou ultrapassou `deadline`.
 */
static bool timespec_reached(const struct timespec *now, const struct timespec *deadline) {
    if (now->tv_sec > deadline->tv_sec) {
        return true;
    }
    if (now->tv_sec == deadline->tv_sec && now->tv_nsec >= deadline->tv_nsec) {
        return true;
    }
    return false;
}

/**
 * @brief Reclama e envia todos os alertas pendentes para os quais este posto é o irmão eleito.
 *
 * O envio ao FIFO ocorre estritamente FORA do mutex da Memória Partilhada para
 * nunca bloquear outros postos durante operações de I/O.
 *
 * @return 0 em sucesso, -1 se ocorreu erro fatal de escrita (ex.: EPIPE).
 */
static int process_elected_alerts(SharedParkState *shm, pid_t my_pid, int fd_alerts) {
    PendingMaintenanceEvent batch[MAX_CLAIM_BATCH];
    int count;
    int i;

    do {
        count = shared_state_claim_elected_events(shm, my_pid, batch, MAX_CLAIM_BATCH);
        if (count < 0) {
            perror("shared_state_claim_elected_events");
            return -1;
        }

        for (i = 0; i < count; i++) {
            char msg[ALERT_MSG_MAX_LEN];
            const char *fmt = (batch[i].type == MAINT_EVENT_ENTER)
                                  ? ALERT_FMT_ENTER_MAINT
                                  : ALERT_FMT_EXIT_MAINT;
            int n = snprintf(msg, sizeof(msg), fmt, (int)batch[i].target_pid);
            if (n < 0 || (size_t)n >= sizeof(msg)) {
                continue;
            }

            if (fifo_send_alert(fd_alerts, msg) == -1) {
                if (errno == EPIPE) {
                    fprintf(stderr,
                            "[POSTO %d] gestor_energia desligou-se (EPIPE no canal de alertas).\n",
                            (int)my_pid);
                    (void)shared_state_request_shutdown(shm);
                } else {
                    perror("fifo_send_alert");
                }
                return -1;
            }

            printf("[POSTO %d] (Eleito) Enviou alerta: \"%s\"\n", (int)my_pid, msg);
            fflush(stdout);
        }
    } while (count == MAX_CLAIM_BATCH && !worker_should_stop(shm));

    return 0;
}

/**
 * @brief Envia uma leitura de potência (ou 0 kW para sinalizar inatividade).
 */
static int send_power_update(SharedParkState *shm,
                             int fd_data,
                             pid_t my_pid,
                             int power_kw,
                             int duration_ms) {
    PowerMessage msg;
    msg.station_pid = my_pid;
    msg.power_kw = power_kw;
    msg.duration_ms = duration_ms;

    if (fifo_send_power(fd_data, &msg) == -1) {
        if (errno == EPIPE) {
            fprintf(stderr,
                    "[POSTO %d] gestor_energia desligou-se (EPIPE no canal de dados).\n",
                    (int)my_pid);
            (void)shared_state_request_shutdown(shm);
        } else {
            perror("fifo_send_power");
        }
        return -1;
    }

    return 0;
}

/**
 * @brief Simula o carregamento completo de um veículo elétrico a potência constante.
 */
static int run_charging_session(SharedParkState *shm,
                                const SimulatorConfig *cfg,
                                pid_t my_pid,
                                int fd_data,
                                int fd_alerts) {
    size_t power_idx = (size_t)rand() % EV_POWER_LEVELS_COUNT;
    int power_kw = EV_POWER_LEVELS_KW[power_idx];
    int sim_minutes = MIN_CHARGE_SIM_MINUTES +
                      (rand() % (MAX_CHARGE_SIM_MINUTES - MIN_CHARGE_SIM_MINUTES + 1));

    /* Converte duração simulada em duração real (ms) usando o fator configurado */
    double real_ms_exact = ((double)sim_minutes * 60.0 * 1000.0) / cfg->time_scale;
    int remaining_ms = (real_ms_exact < 200.0) ? 200 : (int)llround(real_ms_exact);

    printf("[POSTO %d] A carregar EV a %d kW (%d min simulados | %.1f s reais)\n",
           (int)my_pid, power_kw, sim_minutes, (double)remaining_ms / 1000.0);
    fflush(stdout);

    while (remaining_ms > 0 && !worker_should_stop(shm)) {
        int tick_ms = (remaining_ms > REPORT_INTERVAL_MS) ? REPORT_INTERVAL_MS : remaining_ms;
        struct timespec now;
        struct timespec deadline;

        if (clock_gettime(CLOCK_MONOTONIC, &now) == -1) {
            perror("clock_gettime");
            return -1;
        }
        deadline = timespec_add_ms(&now, tick_ms);

        /* Espera reativa até ao próximo tick, despachando alertas eleitos sem latência */
        while (!worker_should_stop(shm)) {
            if (process_elected_alerts(shm, my_pid, fd_alerts) != 0) {
                return -1;
            }
            if (clock_gettime(CLOCK_MONOTONIC, &now) == -1) {
                perror("clock_gettime");
                return -1;
            }
            if (timespec_reached(&now, &deadline)) {
                break;
            }
            if (shared_state_wait_until(shm, my_pid, &deadline) != 0) {
                return -1;
            }
        }

        if (worker_should_stop(shm)) {
            break;
        }

        /* Envia a mesma potência constante em intervalos regulares durante todo o carregamento */
        if (send_power_update(shm, fd_data, my_pid, power_kw, tick_ms) != 0) {
            return -1;
        }

        remaining_ms -= tick_ms;
    }

    /* Fim da carga: informa o gestor que o posto ficou momentaneamente sem carga */
    if (!worker_should_stop(shm)) {
        if (send_power_update(shm, fd_data, my_pid, 0, 0) != 0) {
            return -1;
        }
        if (process_elected_alerts(shm, my_pid, fd_alerts) != 0) {
            return -1;
        }
    }

    return 0;
}

/**
 * @brief Simula um período de falha/manutenção de exatamente `cfg->maint_sec` (45s por omissão).
 */
static int run_maintenance_cycle(SharedParkState *shm,
                                 const SimulatorConfig *cfg,
                                 int station_index,
                                 pid_t my_pid,
                                 int fd_data) {
    unsigned int remaining = cfg->maint_sec;

    printf("[POSTO %d] A entrar em manutenção durante %u segundos...\n",
           (int)my_pid, cfg->maint_sec);
    fflush(stdout);

    /* Garante potência zero no gestor durante a manutenção */
    (void)send_power_update(shm, fd_data, my_pid, 0, 0);

    /*
     * Atualiza estado na Memória Partilhada e enfileira evento de entrada.
     * Este posto NÃO envia o alerta: o irmão eleito acorda e envia-o por si.
     */
    if (shared_state_transition(shm, station_index,
                                STATION_STATE_MAINTENANCE,
                                true, MAINT_EVENT_ENTER) != 0) {
        perror("shared_state_transition (ENTER)");
        return -1;
    }

    /* Simulação de manutenção exatamente durante 45s com sleep(), interrompível por sinal */
    while (remaining > 0 && !worker_should_stop(shm)) {
        remaining = sleep(remaining);
    }

    if (worker_should_stop(shm)) {
        return 0;
    }

    /*
     * Regressa ao estado ATIVO na Memória Partilhada e enfileira evento de saída.
     * Mesmo que este posto tenha o menor PID global, o protocolo garante que
     * será um irmão ativo diferente (`pid != my_pid`) a reportar a saída.
     */
    if (shared_state_transition(shm, station_index,
                                STATION_STATE_ACTIVE,
                                true, MAINT_EVENT_EXIT) != 0) {
        perror("shared_state_transition (EXIT)");
        return -1;
    }

    printf("[POSTO %d] Manutenção terminada; regresso ao estado ATIVO.\n", (int)my_pid);
    fflush(stdout);
    return 0;
}

int station_worker_run(int station_index, SharedParkState *shm, const SimulatorConfig *cfg) {
    pid_t my_pid = getpid();
    int fd_data = -1;
    int fd_alerts = -1;
    int exit_code = EXIT_SUCCESS;

    (void)setvbuf(stdout, NULL, _IOLBF, 0);

    if (install_worker_signals() != 0) {
        exit_code = EXIT_FAILURE;
        goto cleanup;
    }

    /* Barreira de arranque: garante que todos os N irmãos já registaram os seus PIDs na SHM */
    if (shared_state_wait_all_spawned(shm) != 0) {
        perror("shared_state_wait_all_spawned");
        exit_code = EXIT_FAILURE;
        goto cleanup;
    }

    if (worker_should_stop(shm)) {
        goto cleanup;
    }

    fd_data = fifo_client_open_write(FIFO_CARREGAMENTO_PATH);
    if (fd_data == -1) {
        fprintf(stderr, "[POSTO %d] Erro ao abrir '%s': %s\n",
                (int)my_pid, FIFO_CARREGAMENTO_PATH, strerror(errno));
        (void)shared_state_request_shutdown(shm);
        exit_code = EXIT_FAILURE;
        goto cleanup;
    }

    fd_alerts = fifo_client_open_write(FIFO_ALERTAS_PATH);
    if (fd_alerts == -1) {
        fprintf(stderr, "[POSTO %d] Erro ao abrir '%s': %s\n",
                (int)my_pid, FIFO_ALERTAS_PATH, strerror(errno));
        (void)shared_state_request_shutdown(shm);
        exit_code = EXIT_FAILURE;
        goto cleanup;
    }

    seed_worker_rng(station_index);

    /* Ciclo operacional contínuo do posto */
    while (!worker_should_stop(shm)) {
        if (process_elected_alerts(shm, my_pid, fd_alerts) != 0) {
            break;
        }

        if (run_charging_session(shm, cfg, my_pid, fd_data, fd_alerts) != 0) {
            break;
        }

        if (worker_should_stop(shm)) {
            break;
        }

        /* Decisão aleatória de entrada em manutenção após terminar um carregamento */
        if (cfg->maint_prob_pct > 0 && (rand() % 100) < cfg->maint_prob_pct) {
            if (run_maintenance_cycle(shm, cfg, station_index, my_pid, fd_data) != 0) {
                exit_code = EXIT_FAILURE;
                break;
            }
        }
    }

cleanup:
    /* Sinaliza encerramento deste posto na SHM para que eventuais irmãos assumam a eleição */
    if (shm != NULL) {
        (void)shared_state_transition(shm, station_index,
                                      STATION_STATE_TERMINATED,
                                      false, MAINT_EVENT_EXIT);
    }

    if (fd_data >= 0) {
        /* Envio best-effort de potência zero no encerramento (silencioso se gestor já fechou) */
        PowerMessage zero_msg = { .station_pid = my_pid, .power_kw = 0, .duration_ms = 0 };
        (void)fifo_send_power(fd_data, &zero_msg);
        if (close(fd_data) == -1) {
            perror("close (fd_data)");
        }
    }

    if (fd_alerts >= 0) {
        if (close(fd_alerts) == -1) {
            perror("close (fd_alerts)");
        }
    }

    shared_state_detach(shm);
    return exit_code;
}
