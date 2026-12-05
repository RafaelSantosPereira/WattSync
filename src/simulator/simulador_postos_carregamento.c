/**
 * @file simulador_postos_carregamento.c
 * @brief Processo pai responsável por criar e gerir os N postos de carregamento.
 *
 * Responsabilidades:
 *  1. Validar o argumento `N` e opções adicionais via `parse_simulator_args()`;
 *  2. Verificar previamente a disponibilidade dos Named Pipes do `gestor_energia`;
 *  3. Criar a região de Memória Partilhada POSIX (`SharedParkState`);
 *  4. Criar `N` processos filhos com `fork()`, registar os respetivos PIDs na
 *     Memória Partilhada e libertar a barreira de arranque;
 *  5. Aguardar que todos os filhos terminem (`waitpid()`), atualizando a SHM
 *     em caso de término prematuro e propagando sinais de encerramento;
 *  6. Destruir os primitivos de sincronização e remover a Memória Partilhada
 *     (`shm_unlink()`) antes de encerrar.
 */

#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "cli_config.h"
#include "common.h"
#include "ipc_fifo.h"
#include "shared_state.h"
#include "station_worker.h"

/* Flag async-signal-safe definida quando o processo pai recebe SIGINT/SIGTERM */
static volatile sig_atomic_t g_parent_stop = 0;

static void handle_parent_signal(int signo) {
    (void)signo;
    g_parent_stop = 1;
}

/**
 * @brief Configura sinais do processo pai (sem SA_RESTART para interromper waitpid).
 */
static int install_parent_signals(void) {
    struct sigaction sa;
    struct sigaction sa_ign;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_parent_signal;
    if (sigemptyset(&sa.sa_mask) == -1) {
        perror("sigemptyset");
        return -1;
    }
    sa.sa_flags = 0;

    if (sigaction(SIGINT, &sa, NULL) == -1) {
        perror("sigaction(SIGINT)");
        return -1;
    }
    if (sigaction(SIGTERM, &sa, NULL) == -1) {
        perror("sigaction(SIGTERM)");
        return -1;
    }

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
 * @brief Valida se o `gestor_energia` já criou e abriu os Named Pipes antes de criar filhos.
 */
static int verify_manager_available(void) {
    int fd_data;
    int fd_alerts;

    fd_data = fifo_client_open_write(FIFO_CARREGAMENTO_PATH);
    if (fd_data == -1) {
        fprintf(stderr,
                "Erro: Não foi possível ligar a '%s' (%s).\n"
                "Certifique-se de que o programa './gestor_energia' está em execução noutro terminal.\n",
                FIFO_CARREGAMENTO_PATH, strerror(errno));
        return -1;
    }
    (void)close(fd_data);

    fd_alerts = fifo_client_open_write(FIFO_ALERTAS_PATH);
    if (fd_alerts == -1) {
        fprintf(stderr,
                "Erro: Não foi possível ligar a '%s' (%s).\n"
                "Certifique-se de que o programa './gestor_energia' está em execução noutro terminal.\n",
                FIFO_ALERTAS_PATH, strerror(errno));
        return -1;
    }
    (void)close(fd_alerts);

    return 0;
}

/**
 * @brief Propaga encerramento cooperativo e `SIGTERM` para todos os filhos ainda ativos.
 *
 * O envio de `SIGTERM` desperta imediatamente qualquer filho que esteja dentro
 * de `sleep(45)` durante um ciclo de manutenção.
 */
static void signal_alive_children(SharedParkState *shm, const pid_t *child_pids, int count) {
    int i;

    (void)shared_state_request_shutdown(shm);

    for (i = 0; i < count; i++) {
        if (child_pids[i] > 0) {
            if (kill(child_pids[i], SIGTERM) == -1 && errno != ESRCH) {
                perror("kill(SIGTERM)");
            }
        }
    }
}

/**
 * @brief Aguarda pelo término de todos os processos filhos criados (`waitpid`).
 */
static void reap_all_children(SharedParkState *shm, pid_t *child_pids, int spawned_count) {
    int alive = spawned_count;
    bool shutdown_propagated = false;

    while (alive > 0) {
        int status = 0;
        pid_t wpid;

        if ((g_parent_stop != 0 || shared_state_is_shutdown(shm)) && !shutdown_propagated) {
            signal_alive_children(shm, child_pids, spawned_count);
            shutdown_propagated = true;
        }

        wpid = waitpid(-1, &status, 0);
        if (wpid == -1) {
            if (errno == EINTR) {
                continue; /* Reavalia g_parent_stop e volta a aguardar */
            }
            if (errno == ECHILD) {
                break;
            }
            perror("waitpid");
            break;
        }

        /* Marca o filho como colhido na lista local e na Memória Partilhada */
        for (int i = 0; i < spawned_count; i++) {
            if (child_pids[i] == wpid) {
                child_pids[i] = 0;
                alive--;
                break;
            }
        }

        (void)shared_state_mark_terminated_by_pid(shm, wpid);

        if (WIFEXITED(status)) {
            printf("[SIMULADOR] Posto %d terminou (código %d).\n",
                   (int)wpid, WEXITSTATUS(status));
        } else if (WIFSIGNALED(status)) {
            printf("[SIMULADOR] Posto %d terminou por sinal %d.\n",
                   (int)wpid, WTERMSIG(status));
        }
        fflush(stdout);
    }
}

int main(int argc, char *argv[]) {
    SimulatorConfig cfg;
    char shm_name[64];
    SharedParkState *shm = NULL;
    pid_t child_pids[MAX_STATIONS];
    int spawned = 0;
    int i;
    int exit_code = EXIT_SUCCESS;

    (void)setvbuf(stdout, NULL, _IOLBF, 0);
    memset(child_pids, 0, sizeof(child_pids));

    if (parse_simulator_args(argc, argv, &cfg) != 0) {
        print_simulator_usage(argv[0]);
        return EXIT_FAILURE;
    }
    if (cfg.show_help) {
        print_simulator_usage(argv[0]);
        return EXIT_SUCCESS;
    }

    if (install_parent_signals() != 0) {
        return EXIT_FAILURE;
    }

    if (verify_manager_available() != 0) {
        return EXIT_FAILURE;
    }

    if (cfg.num_stations == 1) {
        printf("[AVISO] Apenas 1 posto configurado: segundo o protocolo de alerta, "
               "não existem irmãos para reportar manutenções.\n");
    }

    /* Nome único por instância do simulador em /dev/shm */
    (void)snprintf(shm_name, sizeof(shm_name), "%s%d", SHM_NAME_PREFIX, (int)getpid());

    shm = shared_state_create(shm_name, cfg.num_stations);
    if (shm == NULL) {
        return EXIT_FAILURE;
    }

    printf("[SIMULADOR] A iniciar parque com %d posto(s) (Pai PID %d | Fator tempo: %.2fx | "
           "Manutenção: %u s | Probabilidade: %d%%)\n",
           cfg.num_stations, (int)getpid(), cfg.time_scale,
           cfg.maint_sec, cfg.maint_prob_pct);

    /* Criação dos N processos filhos (postos de carregamento) */
    for (i = 0; i < cfg.num_stations; i++) {
        pid_t pid;

        /* Descarrega buffers stdio antes do fork() para impedir duplicação de linhas */
        fflush(stdout);
        fflush(stderr);

        pid = fork();
        if (pid < 0) {
            perror("fork");
            exit_code = EXIT_FAILURE;
            signal_alive_children(shm, child_pids, spawned);
            break;
        }

        if (pid == 0) {
            /* Código exclusivo do processo filho */
            int worker_rc = station_worker_run(i, shm, &cfg);
            exit(worker_rc);
        }

        /* Código do processo pai: regista o filho na tabela local e na Memória Partilhada */
        child_pids[i] = pid;
        spawned++;

        if (shared_state_register_station(shm, i, pid) != 0) {
            perror("shared_state_register_station");
            exit_code = EXIT_FAILURE;
            signal_alive_children(shm, child_pids, spawned);
            break;
        }
    }

    if (exit_code == EXIT_SUCCESS) {
        printf("[SIMULADOR] Postos criados com PIDs:");
        for (i = 0; i < spawned; i++) {
            printf(" %d", (int)child_pids[i]);
        }
        printf(" (CTRL+C para terminar)\n");
        fflush(stdout);
    }

    /* Desbloqueia todos os filhos simultaneamente (mesmo em erro, para terminarem) */
    if (shared_state_mark_all_spawned(shm) != 0) {
        perror("shared_state_mark_all_spawned");
        signal_alive_children(shm, child_pids, spawned);
        exit_code = EXIT_FAILURE;
    }

    /* Aguarda obrigatoriamente que todos os filhos terminem antes de encerrar */
    reap_all_children(shm, child_pids, spawned);

    /* Limpeza determinística da Memória Partilhada POSIX */
    shared_state_destroy(shm, shm_name);

    printf("[SIMULADOR] Todos os postos terminaram e a Memória Partilhada foi libertada.\n");
    fflush(stdout);

    return exit_code;
}
