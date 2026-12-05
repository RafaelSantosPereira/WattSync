/**
 * @file gestor_energia.c
 * @brief Programa servidor de monitorização central do parque de carregamento.
 *
 * Responsabilidades:
 *  1. Criar e abrir de forma não bloqueante os Named Pipes `/tmp/pipe_carregamento`
 *     e `/tmp/pipe_alertas`;
 *  2. Executar o ciclo principal de monitorização usando `select()` para ler
 *     simultaneamente de ambos os canais sem bloquear em nenhum deles;
 *  3. Atualizar e apresentar no ecrã a energia total acumulada e a potência
 *     instantânea fornecida, bem como destacar os alertas de manutenção;
 *  4. Capturar `SIGINT` (CTRL+C) e `SIGTERM` via `sigaction()` para encerrar
 *     graciosamente, fechando descritores e removendo os FIFOs (`unlink()`).
 */

#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <time.h>
#include <unistd.h>

#include "cli_config.h"
#include "common.h"
#include "energy_tracker.h"
#include "ipc_fifo.h"
#include "protocol.h"

/* Códigos ANSI para destaque visual dos alertas quando a saída é um terminal interativo */
#define ANSI_BOLD_YELLOW "\033[1;33m"
#define ANSI_BOLD_CYAN   "\033[1;36m"
#define ANSI_RESET       "\033[0m"

/* Flag async-signal-safe atualizada apenas no handler de sinal */
static volatile sig_atomic_t g_shutdown_requested = 0;

/**
 * @brief Contexto operacional passado aos callbacks de leitura dos FIFOs.
 */
typedef struct {
    EnergyTracker tracker;
    bool use_colors;
} ManagerContext;

/**
 * @brief Handler de sinais POSIX (`SIGINT`, `SIGTERM`).
 *
 * Mantém-se estritamente async-signal-safe (apenas escreve numa flag atómica).
 * A limpeza dos FIFOs (`unlink`) acontece de forma segura fora do handler.
 */
static void handle_shutdown_signal(int signo) {
    (void)signo;
    g_shutdown_requested = 1;
}

/**
 * @brief Instala os handlers de encerramento gracioso sem `SA_RESTART`.
 *
 * Omitir `SA_RESTART` permite que `select()` seja interrompido imediatamente
 * com `EINTR` ao receber CTRL+C, garantindo resposta instantânea.
 */
static int install_signal_handlers(void) {
    struct sigaction sa;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_shutdown_signal;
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

    return 0;
}

/**
 * @brief Callback invocado por cada mensagem `PowerMessage` recebida em `/tmp/pipe_carregamento`.
 */
static void on_power_message(const PowerMessage *msg, void *ctx_ptr) {
    ManagerContext *ctx = (ManagerContext *)ctx_ptr;
    struct timespec now;
    char energy_str[64];

    if (clock_gettime(CLOCK_MONOTONIC, &now) == -1) {
        perror("clock_gettime");
        return;
    }

    if (energy_tracker_process_reading(&ctx->tracker, msg, &now)) {
        energy_tracker_format_energy(ctx->tracker.total_energy_kwh,
                                     energy_str, sizeof(energy_str));
        printf("[DADOS] Energia total fornecida: %s | [DADOS] Potência a ser fornecida: %d kW\n",
               energy_str,
               ctx->tracker.current_total_power_kw);
        fflush(stdout);
    }
}

/**
 * @brief Extrai o PID de um alerta de entrada em manutenção para atualizar a potência ativa.
 */
static void sync_tracker_from_alert(EnergyTracker *tracker, const char *line) {
    int parsed_pid = 0;

    if (strstr(line, "entrou em manutenção") != NULL) {
        const char *pos = strstr(line, "O posto ");
        if (pos != NULL && sscanf(pos, "O posto %d", &parsed_pid) == 1 && parsed_pid > 0) {
            energy_tracker_mark_station_inactive(tracker, (pid_t)parsed_pid);
        }
    }
}

/**
 * @brief Callback invocado por cada linha de texto recebida em `/tmp/pipe_alertas`.
 */
static void on_alert_line(const char *line, void *ctx_ptr) {
    ManagerContext *ctx = (ManagerContext *)ctx_ptr;

    ctx->tracker.total_alerts++;
    sync_tracker_from_alert(&ctx->tracker, line);

    if (ctx->use_colors) {
        printf("%s[ALERTA] %s%s\n", ANSI_BOLD_YELLOW, line, ANSI_RESET);
    } else {
        printf("[ALERTA] %s\n", line);
    }
    fflush(stdout);
}

/**
 * @brief Executa o loop principal de monitorização multiplexado com `select()`.
 */
static int run_monitoring_loop(const FifoServerChannel *data_ch,
                               const FifoServerChannel *alert_ch,
                               ManagerContext *ctx) {
    PowerStreamBuffer power_buf;
    AlertLineBuffer alert_buf;
    int max_fd = (data_ch->read_fd > alert_ch->read_fd)
                     ? data_ch->read_fd
                     : alert_ch->read_fd;

    power_buffer_init(&power_buf);
    alert_buffer_init(&alert_buf);

    while (!g_shutdown_requested) {
        fd_set rfds;
        struct timeval tv;
        int ready;

        /* select() modifica rfds e tv em Linux; reinicializam-se em cada iteração */
        FD_ZERO(&rfds);
        FD_SET(data_ch->read_fd, &rfds);
        FD_SET(alert_ch->read_fd, &rfds);

        tv.tv_sec = 1;
        tv.tv_usec = 0;

        ready = select(max_fd + 1, &rfds, NULL, NULL, &tv);
        if (ready < 0) {
            if (errno == EINTR) {
                continue; /* Reavalia g_shutdown_requested no topo do ciclo */
            }
            perror("select");
            return -1;
        }

        if (ready == 0) {
            /* Timeout periódico (1s): expira postos silenciosos (ex.: simulador fechado) */
            struct timespec now;
            if (clock_gettime(CLOCK_MONOTONIC, &now) == 0) {
                (void)energy_tracker_expire_stale(&ctx->tracker, &now);
            }
            continue;
        }

        /* Prioridade imediata aos alertas para máxima visibilidade operacional */
        if (FD_ISSET(alert_ch->read_fd, &rfds)) {
            if (fifo_read_alert_lines(alert_ch->read_fd, &alert_buf,
                                      on_alert_line, ctx) == -1) {
                perror("read (/tmp/pipe_alertas)");
                return -1;
            }
        }

        if (FD_ISSET(data_ch->read_fd, &rfds)) {
            if (fifo_read_power_messages(data_ch->read_fd, &power_buf,
                                         on_power_message, ctx) == -1) {
                perror("read (/tmp/pipe_carregamento)");
                return -1;
            }
        }
    }

    return 0;
}

/**
 * @brief Apresenta o resumo final da sessão antes de encerrar o servidor.
 */
static void print_shutdown_summary(const ManagerContext *ctx) {
    char energy_str[64];

    energy_tracker_format_energy(ctx->tracker.total_energy_kwh,
                                 energy_str, sizeof(energy_str));

    printf("\n============================================================\n");
    printf("  WattSync :: gestor_energia a encerrar...\n");
    printf("  Energia total fornecida : %s\n", energy_str);
    printf("  Leituras processadas    : %llu\n",
           (unsigned long long)ctx->tracker.total_readings);
    printf("  Alertas recebidos       : %llu\n",
           (unsigned long long)ctx->tracker.total_alerts);
    printf("  A remover Named Pipes (%s, %s)...\n",
           FIFO_CARREGAMENTO_PATH, FIFO_ALERTAS_PATH);
    printf("============================================================\n");
    fflush(stdout);
}

int main(int argc, char *argv[]) {
    ManagerConfig cfg;
    ManagerContext ctx;
    FifoServerChannel data_ch = { -1, -1 };
    FifoServerChannel alert_ch = { -1, -1 };
    bool data_fifo_created = false;
    bool alert_fifo_created = false;
    int exit_code = EXIT_FAILURE;

    /* Buffering por linha garante saída imediata mesmo quando redirecionada */
    (void)setvbuf(stdout, NULL, _IOLBF, 0);

    if (parse_manager_args(argc, argv, &cfg) != 0) {
        print_manager_usage(argv[0]);
        return EXIT_FAILURE;
    }
    if (cfg.show_help) {
        print_manager_usage(argv[0]);
        return EXIT_SUCCESS;
    }

    if (install_signal_handlers() != 0) {
        return EXIT_FAILURE;
    }

    /* Criação dos Named Pipes exigidos */
    if (fifo_create(FIFO_CARREGAMENTO_PATH) != 0) {
        goto cleanup;
    }
    data_fifo_created = true;

    if (fifo_create(FIFO_ALERTAS_PATH) != 0) {
        goto cleanup;
    }
    alert_fifo_created = true;

    /* Abertura não bloqueante com descritor auxiliar de escrita */
    if (fifo_server_open(FIFO_CARREGAMENTO_PATH, &data_ch) != 0) {
        goto cleanup;
    }
    if (fifo_server_open(FIFO_ALERTAS_PATH, &alert_ch) != 0) {
        goto cleanup;
    }

    energy_tracker_init(&ctx.tracker, cfg.time_scale);
    ctx.use_colors = (isatty(STDOUT_FILENO) == 1);

    if (ctx.use_colors) {
        printf("%s[GESTOR]%s Monitorização iniciada (PID %d | Fator tempo: %.2fx | "
               "1 min real = %.2f h simuladas)\n",
               ANSI_BOLD_CYAN, ANSI_RESET, (int)getpid(),
               cfg.time_scale, cfg.time_scale / 60.0);
    } else {
        printf("[GESTOR] Monitorização iniciada (PID %d | Fator tempo: %.2fx | "
               "1 min real = %.2f h simuladas)\n",
               (int)getpid(), cfg.time_scale, cfg.time_scale / 60.0);
    }
    printf("[GESTOR] A aguardar dados em '%s' e alertas em '%s' (CTRL+C para terminar)...\n",
           FIFO_CARREGAMENTO_PATH, FIFO_ALERTAS_PATH);
    fflush(stdout);

    if (run_monitoring_loop(&data_ch, &alert_ch, &ctx) == 0) {
        exit_code = EXIT_SUCCESS;
    }

    print_shutdown_summary(&ctx);

cleanup:
    fifo_server_close(&alert_ch);
    fifo_server_close(&data_ch);

    if (alert_fifo_created) {
        if (fifo_remove(FIFO_ALERTAS_PATH) != 0) {
            exit_code = EXIT_FAILURE;
        }
    }
    if (data_fifo_created) {
        if (fifo_remove(FIFO_CARREGAMENTO_PATH) != 0) {
            exit_code = EXIT_FAILURE;
        }
    }

    return exit_code;
}
