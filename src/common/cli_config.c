/**
 * @file cli_config.c
 * @brief Implementação do parsing e validação de argumentos de linha de comandos.
 *
 * Usa `strtol()` e `strtod()` em vez de `atoi()`/`atof()` para detetar valores
 * malformados, overflow/underflow, caracteres residuais e intervalos inválidos.
 */

#include "cli_config.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"

/**
 * @brief Converte uma string para inteiro validando intervalo `[min_val, max_val]`.
 */
static int parse_int_in_range(const char *str, int min_val, int max_val, int *out) {
    char *endptr = NULL;
    long val;

    if (str == NULL || str[0] == '\0') {
        return -1;
    }

    errno = 0;
    val = strtol(str, &endptr, 10);
    if (errno != 0 || endptr == str || *endptr != '\0') {
        return -1;
    }
    if (val < (long)min_val || val > (long)max_val) {
        return -1;
    }

    *out = (int)val;
    return 0;
}

/**
 * @brief Converte uma string para double validando finitude e intervalo `[min_val, max_val]`.
 */
static int parse_double_in_range(const char *str, double min_val, double max_val, double *out) {
    char *endptr = NULL;
    double val;

    if (str == NULL || str[0] == '\0') {
        return -1;
    }

    errno = 0;
    val = strtod(str, &endptr);
    if (errno != 0 || endptr == str || *endptr != '\0' || !isfinite(val)) {
        return -1;
    }
    if (val < min_val || val > max_val) {
        return -1;
    }

    *out = val;
    return 0;
}

void print_manager_usage(const char *prog_name) {
    printf("Utilização: %s [-t <fator_tempo>] [-h]\n"
           "\n"
           "Servidor de monitorização de postos de carregamento elétrico.\n"
           "\n"
           "Opções:\n"
           "  -t, --time-scale <fator>  Fator de tempo simulado (h_simuladas / h_reais).\n"
           "                            Exemplos:\n"
           "                              24   -> 1 hora real = 24 horas simuladas\n"
           "                              1440 -> 1 minuto real = 24 horas simuladas (omissão)\n"
           "  -h, --help                Mostra esta ajuda e termina.\n",
           prog_name);
}

void print_simulator_usage(const char *prog_name) {
    printf("Utilização: %s <N> [-t <fator_tempo>] [-m <seg_manutencao>] [-p <prob_pct>] [-h]\n"
           "\n"
           "Simulador de parque com N postos de carregamento (processos filhos).\n"
           "\n"
           "Argumentos:\n"
           "  <N>                       Número de postos de carregamento (%d..%d).\n"
           "\n"
           "Opções:\n"
           "  -t, --time-scale <fator>  Fator de tempo simulado (omissão: %.0f).\n"
           "  -m, --maint-sec <seg>     Duração da manutenção em segundos (omissão: %d).\n"
           "  -p, --maint-prob <pct>    Probabilidade (%%) de manutenção após cada carga (omissão: %d).\n"
           "  -h, --help                Mostra esta ajuda e termina.\n",
           prog_name,
           MIN_STATIONS,
           MAX_STATIONS,
           DEFAULT_TIME_SCALE,
           DEFAULT_MAINTENANCE_SEC,
           DEFAULT_MAINTENANCE_PROB);
}

int parse_manager_args(int argc, char *argv[], ManagerConfig *cfg) {
    int i;

    if (cfg == NULL) {
        return -1;
    }

    cfg->time_scale = DEFAULT_TIME_SCALE;
    cfg->show_help = false;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            cfg->show_help = true;
            return 0;
        }
        if (strcmp(argv[i], "-t") == 0 || strcmp(argv[i], "--time-scale") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Erro: A opção '%s' requer um valor numérico.\n", argv[i]);
                return -1;
            }
            i++;
            if (parse_double_in_range(argv[i], MIN_TIME_SCALE, MAX_TIME_SCALE,
                                      &cfg->time_scale) != 0) {
                fprintf(stderr,
                        "Erro: Fator de tempo inválido '%s' (permitido: %.2f..%.0f).\n",
                        argv[i], MIN_TIME_SCALE, MAX_TIME_SCALE);
                return -1;
            }
        } else {
            fprintf(stderr, "Erro: Argumento desconhecido '%s'.\n", argv[i]);
            return -1;
        }
    }

    return 0;
}

int parse_simulator_args(int argc, char *argv[], SimulatorConfig *cfg) {
    int i;
    bool got_n = false;

    if (cfg == NULL) {
        return -1;
    }

    cfg->num_stations = 0;
    cfg->time_scale = DEFAULT_TIME_SCALE;
    cfg->maint_sec = DEFAULT_MAINTENANCE_SEC;
    cfg->maint_prob_pct = DEFAULT_MAINTENANCE_PROB;
    cfg->show_help = false;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            cfg->show_help = true;
            return 0;
        }
        if (strcmp(argv[i], "-t") == 0 || strcmp(argv[i], "--time-scale") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Erro: A opção '%s' requer um valor numérico.\n", argv[i]);
                return -1;
            }
            i++;
            if (parse_double_in_range(argv[i], MIN_TIME_SCALE, MAX_TIME_SCALE,
                                      &cfg->time_scale) != 0) {
                fprintf(stderr,
                        "Erro: Fator de tempo inválido '%s' (permitido: %.2f..%.0f).\n",
                        argv[i], MIN_TIME_SCALE, MAX_TIME_SCALE);
                return -1;
            }
        } else if (strcmp(argv[i], "-m") == 0 || strcmp(argv[i], "--maint-sec") == 0) {
            int maint_val = 0;
            if (i + 1 >= argc) {
                fprintf(stderr, "Erro: A opção '%s' requer um valor em segundos.\n", argv[i]);
                return -1;
            }
            i++;
            if (parse_int_in_range(argv[i], 1, 3600, &maint_val) != 0) {
                fprintf(stderr,
                        "Erro: Duração de manutenção inválida '%s' (permitido: 1..3600 s).\n",
                        argv[i]);
                return -1;
            }
            cfg->maint_sec = (unsigned int)maint_val;
        } else if (strcmp(argv[i], "-p") == 0 || strcmp(argv[i], "--maint-prob") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Erro: A opção '%s' requer uma percentagem (0..100).\n", argv[i]);
                return -1;
            }
            i++;
            if (parse_int_in_range(argv[i], 0, 100, &cfg->maint_prob_pct) != 0) {
                fprintf(stderr,
                        "Erro: Probabilidade de manutenção inválida '%s' (permitido: 0..100).\n",
                        argv[i]);
                return -1;
            }
        } else if (!got_n && argv[i][0] != '-') {
            if (parse_int_in_range(argv[i], MIN_STATIONS, MAX_STATIONS,
                                   &cfg->num_stations) != 0) {
                fprintf(stderr,
                        "Erro: Número de postos N inválido '%s' (permitido: %d..%d).\n",
                        argv[i], MIN_STATIONS, MAX_STATIONS);
                return -1;
            }
            got_n = true;
        } else {
            fprintf(stderr, "Erro: Argumento inválido ou inesperado '%s'.\n", argv[i]);
            return -1;
        }
    }

    if (!got_n) {
        fprintf(stderr, "Erro: É obrigatório indicar o número de postos <N>.\n");
        return -1;
    }

    return 0;
}
