/**
 * @file energy_tracker.h
 * @brief Módulo de domínio responsável pelo cálculo energético e estado dos postos no gestor.
 *
 * Mantém o somatório acumulado de energia fornecida (em kWh simulados) segundo
 * o fator de escala temporal e rastreia a potência instantânea de cada posto
 * ativo, desacoplado de qualquer chamada de IPC ou consola.
 */

#ifndef WATTSYNC_ENERGY_TRACKER_H
#define WATTSYNC_ENERGY_TRACKER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

#include "common.h"
#include "protocol.h"

/**
 * @brief Estado instantâneo observado pelo gestor para um posto individual.
 */
typedef struct {
    pid_t pid;
    int current_power_kw;
    struct timespec last_seen;
    bool active;
} TrackedStation;

/**
 * @brief Agregador de métricas energéticas do parque de carregamento.
 */
typedef struct {
    double time_scale;                          /**< Horas simuladas por hora real. */
    double total_energy_kwh;                    /**< Energia total acumulada (kWh). */
    int current_total_power_kw;                 /**< Soma da potência instantânea ativa (kW). */
    uint64_t total_readings;                    /**< Total de leituras >0 processadas. */
    uint64_t total_alerts;                      /**< Total de alertas recebidos. */
    TrackedStation stations[MAX_TRACKED_STATIONS];
} EnergyTracker;

/**
 * @brief Inicializa o rastreador com o fator de tempo simulado.
 */
void energy_tracker_init(EnergyTracker *tracker, double time_scale);

/**
 * @brief Processa uma mensagem de potência recebida no instante `now`.
 *
 * Quando `msg->power_kw > 0`, calcula:
 *   `delta_kwh = power_kw * (duration_ms / 3600000.0) * time_scale`
 * e acumula no total. Quando `msg->power_kw == 0`, marca o posto como inativo.
 *
 * @param tracker Instância do rastreador.
 * @param msg     Leitura recebida do canal de dados.
 * @param now     Instante atual (`CLOCK_MONOTONIC`).
 * @return true se a leitura contribuiu com potência > 0 (deve imprimir `[DADOS]`),
 *         false caso contrário.
 */
bool energy_tracker_process_reading(EnergyTracker *tracker,
                                    const PowerMessage *msg,
                                    const struct timespec *now);

/**
 * @brief Marca um posto específico como inativo (potência 0 kW).
 *
 * Útil quando o gestor recebe um alerta de entrada em manutenção antes mesmo
 * de qualquer leitura de potência zero ou timeout.
 */
void energy_tracker_mark_station_inactive(EnergyTracker *tracker, pid_t station_pid);

/**
 * @brief Expira postos que não enviam telemetria há mais de `STATION_TIMEOUT_SEC`.
 *
 * @return Número de postos expirados nesta verificação.
 */
int energy_tracker_expire_stale(EnergyTracker *tracker, const struct timespec *now);

/**
 * @brief Formata um valor de energia em kWh escolhendo automaticamente a unidade (kWh/MWh/GWh).
 */
void energy_tracker_format_energy(double total_kwh, char *out_buf, size_t out_size);

#endif /* WATTSYNC_ENERGY_TRACKER_H */
