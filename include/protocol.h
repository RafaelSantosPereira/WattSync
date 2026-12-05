/**
 * @file protocol.h
 * @brief Definição do protocolo IPC entre o simulador e o gestor de energia.
 *
 * Separa os contratos dos dois canais de comunicação:
 *  1. Canal de Dados (`/tmp/pipe_carregamento`): estrutura binária composta
 *     exclusivamente por inteiros, garantindo escritas atómicas (<= PIPE_BUF).
 *  2. Canal de Alertas (`/tmp/pipe_alertas`): mensagens textuais delimitadas
 *     por '\n', também inferiores a PIPE_BUF para evitar intercalação.
 */

#ifndef WATTSYNC_PROTOCOL_H
#define WATTSYNC_PROTOCOL_H

#include <limits.h>
#include <sys/types.h>

/**
 * @brief Mensagem binária enviada pelos postos no canal de dados.
 *
 * Decisão de implementação:
 * Em vez de enviar apenas um `int` anónimo, inclui-se o `station_pid` e a
 * `duration_ms` (todos inteiros, totalizando 12 bytes << PIPE_BUF).
 * Isto permite ao `gestor_energia`:
 *  - Calcular a energia acumulada com exatidão física mesmo em intervalos parciais;
 *  - Conhecer a potência agregada instantânea de todos os postos ativos sem
 *    duplicar nem perder leituras quando um posto entra em manutenção (`power_kw == 0`).
 */
typedef struct {
    pid_t station_pid; /**< PID do posto de carregamento emissor. */
    int power_kw;      /**< Potência fornecida em kW (>0 ativo; 0 inativo/manutenção). */
    int duration_ms;   /**< Duração real (ms) correspondente a esta leitura de potência. */
} PowerMessage;

/* Tamanho máximo de uma linha de alerta (muito abaixo de PIPE_BUF = 4096 em Linux) */
#define ALERT_MSG_MAX_LEN 256

/* Modelos de mensagem de alerta definidos na especificação */
#define ALERT_FMT_ENTER_MAINT "Aviso: O posto %d entrou em manutenção."
#define ALERT_FMT_EXIT_MAINT  "Aviso: O posto %d terminou a manutenção."

/* Garantia em tempo de compilação de atomicidade das escritas nos FIFOs */
_Static_assert(sizeof(PowerMessage) <= PIPE_BUF,
               "PowerMessage deve caber em PIPE_BUF para escrita atómica em FIFO");
_Static_assert(ALERT_MSG_MAX_LEN <= PIPE_BUF,
               "Mensagens de alerta devem caber em PIPE_BUF para escrita atómica em FIFO");

#endif /* WATTSYNC_PROTOCOL_H */
