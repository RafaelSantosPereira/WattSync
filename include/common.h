/**
 * @file common.h
 * @brief Constantes globais e parâmetros partilhados pelo sistema WattSync.
 *
 * Centraliza os caminhos dos Named Pipes, limites operacionais e valores por
 * omissão da simulação de tempo para garantir consistência entre o servidor
 * (`gestor_energia`) e o simulador (`simulador_postos_carregamento`).
 */

#ifndef WATTSYNC_COMMON_H
#define WATTSYNC_COMMON_H

/* Caminhos dos Named Pipes (FIFOs) exigidos pela especificação */
#define FIFO_CARREGAMENTO_PATH "/tmp/pipe_carregamento"
#define FIFO_ALERTAS_PATH      "/tmp/pipe_alertas"

/* Permissões POSIX para criação dos FIFOs e memória partilhada */
#define FIFO_PERMISSIONS 0660
#define SHM_PERMISSIONS  0600

/*
 * Parâmetro de tempo simulado:
 * Fator adimensional = horas_simuladas / horas_reais.
 *
 * Exemplos do enunciado:
 *  - 1 hora real   -> 24 horas simuladas => fator = 24.0
 *  - 1 minuto real -> 24 horas simuladas => fator = 1440.0 (24 * 60)
 *
 * Por omissão usa-se 1440.0 (1 min real = 24h simuladas), tornando a evolução
 * energética e os ciclos de carregamento rapidamente observáveis em consola.
 */
#define DEFAULT_TIME_SCALE 1440.0
#define MIN_TIME_SCALE     0.01
#define MAX_TIME_SCALE     1000000.0

/* Limites de postos de carregamento */
#define MIN_STATIONS         1
#define MAX_STATIONS         64
#define MAX_TRACKED_STATIONS 256

/* Parâmetros temporais da simulação de carregamento */
#define REPORT_INTERVAL_MS     1000  /* Envio regular de potência a cada 1 segundo real */
#define MIN_CHARGE_SIM_MINUTES 30    /* Duração mínima simulada de carregamento (0.5 h) */
#define MAX_CHARGE_SIM_MINUTES 240   /* Duração máxima simulada de carregamento (4.0 h) */

/* Parâmetros de falha / manutenção */
#define DEFAULT_MAINTENANCE_SEC     45 /* Duração obrigatória de manutenção: sleep(45) */
#define DEFAULT_MAINTENANCE_PROB    20 /* Probabilidade (%) de entrar em manutenção entre carros */

/* Tempo sem telemetria após o qual o gestor considera um posto inativo */
#define STATION_TIMEOUT_SEC 5.0

/* Prefixo para o objeto de Memória Partilhada POSIX (/dev/shm) */
#define SHM_NAME_PREFIX "/wattsync_park_"

#endif /* WATTSYNC_COMMON_H */
