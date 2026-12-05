/**
 * @file cli_config.h
 * @brief Parsing e validação de argumentos de linha de comandos.
 *
 * Isola o tratamento de opções CLI para `gestor_energia` e
 * `simulador_postos_carregamento`, mantendo os `main()` limpos e testáveis.
 */

#ifndef WATTSYNC_CLI_CONFIG_H
#define WATTSYNC_CLI_CONFIG_H

#include <stdbool.h>

/**
 * @brief Configuração validada do programa `gestor_energia`.
 */
typedef struct {
    double time_scale; /**< Fator de conversão (horas simuladas por hora real). */
    bool show_help;    /**< Verdadeiro se o utilizador pediu `-h` ou `--help`. */
} ManagerConfig;

/**
 * @brief Configuração validada do programa `simulador_postos_carregamento`.
 */
typedef struct {
    int num_stations;         /**< Número N de postos (processos filhos) a criar. */
    double time_scale;        /**< Fator de conversão de tempo simulado. */
    unsigned int maint_sec;   /**< Duração da manutenção em segundos (omissão: 45s). */
    int maint_prob_pct;       /**< Probabilidade (%) de manutenção após cada carga. */
    bool show_help;           /**< Verdadeiro se o utilizador pediu `-h` ou `--help`. */
} SimulatorConfig;

/**
 * @brief Analisa e valida os argumentos de `gestor_energia`.
 *
 * @param argc Número de argumentos.
 * @param argv Vetor de argumentos.
 * @param cfg  Estrutura de destino preenchida em caso de sucesso.
 * @return 0 em sucesso, -1 em caso de erro de argumentos (mensagem escrita em stderr).
 */
int parse_manager_args(int argc, char *argv[], ManagerConfig *cfg);

/**
 * @brief Analisa e valida os argumentos de `simulador_postos_carregamento`.
 *
 * @param argc Número de argumentos.
 * @param argv Vetor de argumentos.
 * @param cfg  Estrutura de destino preenchida em caso de sucesso.
 * @return 0 em sucesso, -1 em caso de erro de argumentos (mensagem escrita em stderr).
 */
int parse_simulator_args(int argc, char *argv[], SimulatorConfig *cfg);

/**
 * @brief Imprime instruções de utilização do `gestor_energia`.
 */
void print_manager_usage(const char *prog_name);

/**
 * @brief Imprime instruções de utilização do `simulador_postos_carregamento`.
 */
void print_simulator_usage(const char *prog_name);

#endif /* WATTSYNC_CLI_CONFIG_H */
