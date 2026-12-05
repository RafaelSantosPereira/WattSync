# ==============================================================================
# WattSync - Makefile
# Sistema de Simulação e Monitorização de Postos de Carregamento Elétrico
# ==============================================================================

CC       := gcc
CFLAGS   := -std=c11 -D_POSIX_C_SOURCE=200809L -Iinclude \
            -Wall -Wextra -Werror -Wpedantic -Wshadow -Wconversion \
            -Wstrict-prototypes -Wmissing-prototypes -MMD -MP
LDFLAGS  := -pthread
LDLIBS   := -lrt -lm

# Modo release por omissão; usar `make DEBUG=1` para símbolos e sanitizers
ifeq ($(DEBUG),1)
    CFLAGS  += -g3 -O0 -fsanitize=address,undefined
    LDFLAGS += -fsanitize=address,undefined
else
    CFLAGS  += -O2 -g
endif

BUILD_DIR := build

# Executáveis finais na raiz do repositório (conforme especificado no enunciado)
BIN_MANAGER   := gestor_energia
BIN_SIMULATOR := simulador_postos_carregamento
BIN_UNIT_TEST := $(BUILD_DIR)/test_unit

# Fontes por módulo (separação de responsabilidades)
COMMON_SRCS := \
	src/common/cli_config.c \
	src/common/ipc_fifo.c

MANAGER_SRCS := \
	src/manager/energy_tracker.c \
	src/manager/gestor_energia.c

SIMULATOR_SRCS := \
	src/simulator/shared_state.c \
	src/simulator/station_worker.c \
	src/simulator/simulador_postos_carregamento.c

UNIT_TEST_SRCS := \
	tests/test_unit.c \
	src/common/cli_config.c \
	src/manager/energy_tracker.c \
	src/simulator/shared_state.c

# Ficheiros objeto correspondentes em build/
COMMON_OBJS    := $(patsubst %.c,$(BUILD_DIR)/%.o,$(COMMON_SRCS))
MANAGER_OBJS   := $(patsubst %.c,$(BUILD_DIR)/%.o,$(MANAGER_SRCS))
SIMULATOR_OBJS := $(patsubst %.c,$(BUILD_DIR)/%.o,$(SIMULATOR_SRCS))
UNIT_TEST_OBJS := $(patsubst %.c,$(BUILD_DIR)/%.o,$(UNIT_TEST_SRCS))

ALL_DEPS := $(COMMON_OBJS:.o=.d) $(MANAGER_OBJS:.o=.d) $(SIMULATOR_OBJS:.o=.d) $(UNIT_TEST_OBJS:.o=.d)

.PHONY: all clean test test-unit test-integration help

all: $(BIN_MANAGER) $(BIN_SIMULATOR)

$(BIN_MANAGER): $(COMMON_OBJS) $(MANAGER_OBJS)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(BIN_SIMULATOR): $(COMMON_OBJS) $(SIMULATOR_OBJS)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(BIN_UNIT_TEST): $(UNIT_TEST_OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(BUILD_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

test-unit: $(BIN_UNIT_TEST)
	./$(BIN_UNIT_TEST)

test-integration: $(BIN_MANAGER) $(BIN_SIMULATOR)
	bash tests/test_integration.sh

test: test-unit test-integration

clean:
	rm -rf $(BUILD_DIR) $(BIN_MANAGER) $(BIN_SIMULATOR)

help:
	@echo "Targets disponíveis:"
	@echo "  make                 - Compila gestor_energia e simulador_postos_carregamento"
	@echo "  make DEBUG=1         - Compila com símbolos de depuração e ASan/UBSan"
	@echo "  make test            - Executa testes unitários e de integração"
	@echo "  make test-unit       - Executa apenas os testes unitários"
	@echo "  make test-integration- Executa apenas o teste de integração end-to-end"
	@echo "  make clean           - Remove ficheiros objeto e executáveis"

-include $(ALL_DEPS)
