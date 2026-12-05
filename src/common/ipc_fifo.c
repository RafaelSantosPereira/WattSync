/**
 * @file ipc_fifo.c
 * @brief Implementação robusta da camada de IPC sobre Named Pipes (FIFOs).
 *
 * Notas de implementação sobre POSIX FIFOs:
 *  1. No servidor (`gestor_energia`), cada FIFO é aberto primeiro em
 *     `O_RDONLY | O_NONBLOCK` e logo de seguida com um descritor auxiliar em
 *     `O_WRONLY | O_NONBLOCK`. Este padrão estritamente POSIX evita:
 *       - Bloqueio na abertura antes de qualquer simulador arrancar;
 *       - Busy-loop de 100% CPU em `select()` por EOF contínuo quando não há
 *         escritores externos ligados ou entre reinícios do simulador.
 *  2. No cliente (`simulador_postos_carregamento`), a abertura inicial usa
 *     `O_WRONLY | O_NONBLOCK` para detetar imediatamente (`ENXIO`/`ENOENT`) se
 *     o `gestor_energia` não está ativo, desativando depois `O_NONBLOCK` via
 *     `fcntl()` para que escritas concorrentes não falhem com `EAGAIN`.
 *  3. Todas as mensagens (`PowerMessage` e alertas) são inferiores a `PIPE_BUF`,
 *     garantindo escritas atómicas pelo kernel sem intercalação de bytes.
 */

#include "ipc_fifo.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "common.h"

int fifo_create(const char *path) {
    struct stat st;

    if (path == NULL) {
        errno = EINVAL;
        return -1;
    }

    /* Se o caminho já existe (ex.: término abrupto anterior por SIGKILL),
     * validamos se é efetivamente um FIFO antes de o recriar de forma limpa. */
    if (lstat(path, &st) == 0) {
        if (!S_ISFIFO(st.st_mode)) {
            fprintf(stderr,
                    "Erro: '%s' já existe mas não é um Named Pipe (FIFO).\n",
                    path);
            errno = EEXIST;
            return -1;
        }
        if (unlink(path) == -1 && errno != ENOENT) {
            perror("unlink (limpeza de FIFO antigo)");
            return -1;
        }
    } else if (errno != ENOENT) {
        perror("lstat (verificação de FIFO)");
        return -1;
    }

    if (mkfifo(path, FIFO_PERMISSIONS) == -1) {
        fprintf(stderr, "Erro ao criar FIFO '%s': %s\n", path, strerror(errno));
        return -1;
    }

    return 0;
}

int fifo_server_open(const char *path, FifoServerChannel *channel) {
    int rfd;
    int wfd;

    if (path == NULL || channel == NULL) {
        errno = EINVAL;
        return -1;
    }

    channel->read_fd = -1;
    channel->dummy_write_fd = -1;

    /* 1. Abrir extremidade de leitura sem bloquear */
    rfd = open(path, O_RDONLY | O_NONBLOCK);
    if (rfd == -1) {
        fprintf(stderr, "Erro ao abrir FIFO '%s' para leitura: %s\n",
                path, strerror(errno));
        return -1;
    }

    /* 2. Abrir extremidade auxiliar de escrita para impedir EOF permanente no select() */
    wfd = open(path, O_WRONLY | O_NONBLOCK);
    if (wfd == -1) {
        fprintf(stderr, "Erro ao abrir descritor auxiliar de escrita em '%s': %s\n",
                path, strerror(errno));
        (void)close(rfd);
        return -1;
    }

    channel->read_fd = rfd;
    channel->dummy_write_fd = wfd;
    return 0;
}

void fifo_server_close(FifoServerChannel *channel) {
    if (channel == NULL) {
        return;
    }

    if (channel->dummy_write_fd >= 0) {
        if (close(channel->dummy_write_fd) == -1) {
            perror("close (dummy_write_fd)");
        }
        channel->dummy_write_fd = -1;
    }

    if (channel->read_fd >= 0) {
        if (close(channel->read_fd) == -1) {
            perror("close (read_fd)");
        }
        channel->read_fd = -1;
    }
}

int fifo_remove(const char *path) {
    if (path == NULL) {
        return 0;
    }

    if (unlink(path) == -1 && errno != ENOENT) {
        fprintf(stderr, "Erro ao remover FIFO '%s': %s\n", path, strerror(errno));
        return -1;
    }

    return 0;
}

int fifo_client_open_write(const char *path) {
    int fd;
    int flags;

    if (path == NULL) {
        errno = EINVAL;
        return -1;
    }

    /* Abertura não bloqueante falha imediatamente com ENXIO se o servidor não tiver aberto leitura */
    fd = open(path, O_WRONLY | O_NONBLOCK);
    if (fd == -1) {
        return -1;
    }

    /* Desativar O_NONBLOCK após ligação confirmada para que write() bloqueie apenas se o buffer encher */
    flags = fcntl(fd, F_GETFL);
    if (flags == -1 || fcntl(fd, F_SETFL, flags & ~O_NONBLOCK) == -1) {
        int saved_errno = errno;
        (void)close(fd);
        errno = saved_errno;
        return -1;
    }

    return fd;
}

int fifo_write_all(int fd, const void *buf, size_t len) {
    const unsigned char *ptr = (const unsigned char *)buf;
    size_t remaining = len;

    while (remaining > 0) {
        ssize_t written = write(fd, ptr, remaining);
        if (written < 0) {
            if (errno == EINTR) {
                continue; /* Chamada interrompida por sinal: tentar novamente */
            }
            return -1;
        }
        ptr += (size_t)written;
        remaining -= (size_t)written;
    }

    return 0;
}

int fifo_send_power(int fd, const PowerMessage *msg) {
    if (msg == NULL) {
        errno = EINVAL;
        return -1;
    }
    /* Escrita única de sizeof(PowerMessage) == 12 bytes (atómica em POSIX) */
    return fifo_write_all(fd, msg, sizeof(*msg));
}

int fifo_send_alert(int fd, const char *alert_text) {
    char frame[ALERT_MSG_MAX_LEN];
    int n;

    if (alert_text == NULL) {
        errno = EINVAL;
        return -1;
    }

    /* Acrescenta '\n' como delimitador de mensagem e garante terminação segura */
    n = snprintf(frame, sizeof(frame), "%s\n", alert_text);
    if (n < 0 || (size_t)n >= sizeof(frame)) {
        errno = EMSGSIZE;
        return -1;
    }

    return fifo_write_all(fd, frame, (size_t)n);
}

void power_buffer_init(PowerStreamBuffer *buf) {
    if (buf != NULL) {
        buf->len = 0;
    }
}

int fifo_read_power_messages(int fd,
                             PowerStreamBuffer *buf,
                             void (*on_msg)(const PowerMessage *msg, void *ctx),
                             void *user_ctx) {
    if (buf == NULL || on_msg == NULL) {
        errno = EINVAL;
        return -1;
    }

    for (;;) {
        size_t space = sizeof(buf->bytes) - buf->len;
        ssize_t nread;

        if (space == 0) {
            /* Proteção defensiva: nunca deverá ocorrer porque drenamos mensagens abaixo */
            buf->len = 0;
            space = sizeof(buf->bytes);
        }

        nread = read(fd, buf->bytes + buf->len, space);
        if (nread < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break; /* Todos os dados atualmente disponíveis foram drenados */
            }
            return -1;
        }
        if (nread == 0) {
            break; /* EOF */
        }

        buf->len += (size_t)nread;

        /* Descodifica todas as estruturas PowerMessage completas acumuladas no buffer */
        while (buf->len >= sizeof(PowerMessage)) {
            PowerMessage msg;
            memcpy(&msg, buf->bytes, sizeof(PowerMessage));

            buf->len -= sizeof(PowerMessage);
            if (buf->len > 0) {
                memmove(buf->bytes, buf->bytes + sizeof(PowerMessage), buf->len);
            }

            on_msg(&msg, user_ctx);
        }
    }

    return 0;
}

void alert_buffer_init(AlertLineBuffer *buf) {
    if (buf != NULL) {
        buf->len = 0;
    }
}

int fifo_read_alert_lines(int fd,
                          AlertLineBuffer *buf,
                          void (*on_line)(const char *line, void *ctx),
                          void *user_ctx) {
    if (buf == NULL || on_line == NULL) {
        errno = EINVAL;
        return -1;
    }

    for (;;) {
        /* Reserva sempre 1 byte para o terminador '\0' se precisarmos de descarregar uma linha cheia */
        size_t space = (sizeof(buf->bytes) - 1) - buf->len;
        ssize_t nread;
        char *newline_ptr;

        if (space == 0) {
            /* Linha excedeu o limite máximo sem '\n': emite como fallback e reinicia buffer */
            buf->bytes[buf->len] = '\0';
            on_line(buf->bytes, user_ctx);
            buf->len = 0;
            space = sizeof(buf->bytes) - 1;
        }

        nread = read(fd, buf->bytes + buf->len, space);
        if (nread < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break; /* Canal drenado sem bloquear */
            }
            return -1;
        }
        if (nread == 0) {
            break;
        }

        buf->len += (size_t)nread;

        /* Extrai todas as linhas completas delimitadas por '\n' */
        while ((newline_ptr = (char *)memchr(buf->bytes, '\n', buf->len)) != NULL) {
            size_t line_len = (size_t)(newline_ptr - buf->bytes);
            char line[ALERT_MSG_MAX_LEN];
            size_t copy_len = line_len < (sizeof(line) - 1) ? line_len : (sizeof(line) - 1);

            memcpy(line, buf->bytes, copy_len);
            line[copy_len] = '\0';

            /* Remove eventuais '\r' finais */
            if (copy_len > 0 && line[copy_len - 1] == '\r') {
                line[copy_len - 1] = '\0';
            }

            /* Avança o buffer para lá do '\n' */
            buf->len -= (line_len + 1);
            if (buf->len > 0) {
                memmove(buf->bytes, newline_ptr + 1, buf->len);
            }

            if (line[0] != '\0') {
                on_line(line, user_ctx);
            }
        }
    }

    return 0;
}
