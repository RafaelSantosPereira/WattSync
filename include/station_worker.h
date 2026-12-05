/**
 * @file station_worker.h
 * @brief Ciclo de vida de cada posto de carregamento (processo filho).
 *
 * Encapsula a geração de sessões de carregamento de veículos elétricos, o envio
 * periódico da potência no canal de dados, a simulação de falhas/manutenção
 * (`sleep(45)`) e o envio de alertas quando eleito como irmão de menor PID ativo.
 */

#ifndef WATTSYNC_STATION_WORKER_H
#define WATTSYNC_STATION_WORKER_H

#include "cli_config.h"
#include "shared_state.h"

/**
 * @brief Ponto de entrada executado por cada processo filho após `fork()`.
 *
 * @param station_index Índice único do posto na tabela de Memória Partilhada (0..N-1).
 * @param shm           Ponteiro herdado para a Memória Partilhada POSIX.
 * @param cfg           Configuração validada do simulador.
 * @return Código de saída do processo filho (`EXIT_SUCCESS` ou `EXIT_FAILURE`).
 */
int station_worker_run(int station_index, SharedParkState *shm, const SimulatorConfig *cfg);

#endif /* WATTSYNC_STATION_WORKER_H */
