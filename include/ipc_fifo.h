/**
 * @file ipc_fifo.h
 * @brief Camada de abstração segura para comunicação via Named Pipes (FIFOs).
 *
 * Encapsula criação (`mkfifo`), abertura não bloqueante (com descritor auxiliar
 * de escrita no servidor para evitar busy-loop de EOF no `select()`), remoção
 * (`unlink`), escrita completa segura contra `EINTR`/`EPIPE`, e buffers de
 * reconstrução de mensagens binárias e linhas de texto.
 */

#ifndef WATTSYNC_IPC_FIFO_H
#define WATTSYNC_IPC_FIFO_H

#include <stddef.h>

#include "protocol.h"

/**
 * @brief Par de descritores gerido pelo servidor (`gestor_energia`) para um FIFO.
 *
 * `read_fd` é aberto em modo `O_RDONLY | O_NONBLOCK` para leitura multiplexada.
 * `dummy_write_fd` é mantido aberto em `O_WRONLY | O_NONBLOCK` para que o kernel
 * nunca sinalize EOF permanente quando não existem simuladores ligados.
 */
typedef struct {
    int read_fd;
    int dummy_write_fd;
} FifoServerChannel;

/**
 * @brief Buffer acumulador para leitura não bloqueante de registos `PowerMessage`.
 */
typedef struct {
    unsigned char bytes[sizeof(PowerMessage) * 32];
    size_t len;
} PowerStreamBuffer;

/**
 * @brief Buffer acumulador para leitura linha-a-linha de alertas textuais.
 */
typedef struct {
    char bytes[ALERT_MSG_MAX_LEN * 8];
    size_t len;
} AlertLineBuffer;

/**
 * @brief Cria (ou recria de forma limpa) um Named Pipe no sistema de ficheiros.
 *
 * Rejeita caso o caminho já exista e não seja um FIFO (proteção contra apagar
 * ficheiros regulares).
 *
 * @param path Caminho absoluto do FIFO.
 * @return 0 em sucesso, -1 em erro (com diagnóstico em stderr).
 */
int fifo_create(const char *path);

/**
 * @brief Abre um FIFO do lado do servidor (leitura não bloqueante + writer auxiliar).
 *
 * @param path    Caminho do FIFO previamente criado.
 * @param channel Estrutura inicializada com os dois descritores.
 * @return 0 em sucesso, -1 em erro.
 */
int fifo_server_open(const char *path, FifoServerChannel *channel);

/**
 * @brief Fecha os descritores de um canal do servidor.
 */
void fifo_server_close(FifoServerChannel *channel);

/**
 * @brief Remove um Named Pipe do sistema de ficheiros via `unlink()`.
 *
 * Ignora `ENOENT` caso já tenha sido removido.
 *
 * @param path Caminho do FIFO.
 * @return 0 em sucesso, -1 em erro.
 */
int fifo_remove(const char *path);

/**
 * @brief Abre um FIFO do lado do cliente para escrita.
 *
 * Verifica imediatamente com `O_NONBLOCK` se o servidor (`gestor_energia`) tem
 * o descritor de leitura aberto (`ENXIO`/`ENOENT`), falhando rapidamente com
 * mensagem clara em vez de bloquear indefinidamente; em seguida desativa
 * `O_NONBLOCK` para escritas fiáveis.
 *
 * @param path Caminho do FIFO.
 * @return Descritor válido (>= 0) em sucesso, ou -1 em erro.
 */
int fifo_client_open_write(const char *path);

/**
 * @brief Escreve exatamente `len` bytes num descritor, tratando `EINTR`.
 *
 * @param fd  Descritor de destino.
 * @param buf Dados a enviar.
 * @param len Número de bytes.
 * @return 0 em sucesso, -1 em erro (`errno == EPIPE` indica desconexão do servidor).
 */
int fifo_write_all(int fd, const void *buf, size_t len);

/**
 * @brief Envia uma mensagem binária `PowerMessage` para o canal de dados.
 */
int fifo_send_power(int fd, const PowerMessage *msg);

/**
 * @brief Envia uma mensagem textual de alerta (acrescentando `\n`) para o canal de alertas.
 */
int fifo_send_alert(int fd, const char *alert_text);

/**
 * @brief Inicializa o buffer de leitura binária de potência.
 */
void power_buffer_init(PowerStreamBuffer *buf);

/**
 * @brief Drena bytes disponíveis do FIFO de dados e invoca o callback por cada `PowerMessage`.
 *
 * @param fd       Descritor de leitura não bloqueante.
 * @param buf      Buffer persistente entre chamadas ao `select()`.
 * @param on_msg   Função invocada para cada mensagem completa descodificada.
 * @param user_ctx Contexto passado ao callback.
 * @return 0 em sucesso, -1 em erro fatal de I/O.
 */
int fifo_read_power_messages(int fd,
                             PowerStreamBuffer *buf,
                             void (*on_msg)(const PowerMessage *msg, void *ctx),
                             void *user_ctx);

/**
 * @brief Inicializa o buffer de leitura textual de alertas.
 */
void alert_buffer_init(AlertLineBuffer *buf);

/**
 * @brief Drena bytes disponíveis do FIFO de alertas e invoca o callback por cada linha completa.
 *
 * @param fd       Descritor de leitura não bloqueante.
 * @param buf      Buffer persistente entre chamadas ao `select()`.
 * @param on_line  Função invocada para cada alerta (sem `\n` final).
 * @param user_ctx Contexto passado ao callback.
 * @return 0 em sucesso, -1 em erro fatal de I/O.
 */
int fifo_read_alert_lines(int fd,
                          AlertLineBuffer *buf,
                          void (*on_line)(const char *line, void *ctx),
                          void *user_ctx);

#endif /* WATTSYNC_IPC_FIFO_H */
