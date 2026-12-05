#!/usr/bin/env bash
# ==============================================================================
# WattSync - Teste de Integração End-to-End
# Valida os dois binários em execução concorrente real:
#  1. Falha controlada do simulador se o gestor_energia não estiver ativo;
#  2. Criação de Named Pipes (/tmp/pipe_carregamento e /tmp/pipe_alertas);
#  3. Fluxo contínuo de dados [DADOS] e alertas [ALERTA] (entrada e saída);
#  4. Regra estrita de eleição: nenhum posto reporta a sua própria manutenção;
#  5. Encerramento gracioso via SIGINT, recolha de filhos e unlink() dos FIFOs;
#  6. Deteção de EPIPE pelo simulador quando o gestor_energia encerra primeiro.
# ==============================================================================

set -euo pipefail

TMP_DIR="$(mktemp -d)"
MANAGER_LOG="${TMP_DIR}/manager.log"
SIM_LOG="${TMP_DIR}/simulator.log"
MANAGER_PID=""
SIM_PID=""

cleanup() {
    if [[ -n "${SIM_PID}" ]] && kill -0 "${SIM_PID}" 2>/dev/null; then
        kill -TERM "${SIM_PID}" 2>/dev/null || true
        wait "${SIM_PID}" 2>/dev/null || true
    fi
    if [[ -n "${MANAGER_PID}" ]] && kill -0 "${MANAGER_PID}" 2>/dev/null; then
        kill -INT "${MANAGER_PID}" 2>/dev/null || true
        wait "${MANAGER_PID}" 2>/dev/null || true
    fi
    rm -rf "${TMP_DIR}"
}
trap cleanup EXIT

echo "=== WattSync :: Teste de Integração End-to-End ==="

# Garantir ambiente limpo antes do arranque
rm -f /tmp/pipe_carregamento /tmp/pipe_alertas

# 1. Simulador deve falhar imediatamente se o gestor_energia não existir
echo "[1/6] Verificar falha controlada sem gestor_energia..."
if ./simulador_postos_carregamento 3 >/dev/null 2>&1; then
    echo "FALHA: simulador deveria falhar quando gestor_energia não está ativo."
    exit 1
fi
echo "      OK"

# 2. Arrancar gestor_energia e validar criação dos FIFOs
echo "[2/6] Arrancar gestor_energia e verificar criação dos Named Pipes..."
./gestor_energia -t 1440 >"${MANAGER_LOG}" 2>&1 &
MANAGER_PID=$!

for _ in $(seq 1 20); do
    if [[ -p /tmp/pipe_carregamento && -p /tmp/pipe_alertas ]]; then
        break
    fi
    sleep 0.1
done

if [[ ! -p /tmp/pipe_carregamento || ! -p /tmp/pipe_alertas ]]; then
    echo "FALHA: Named Pipes não foram criados pelo gestor_energia."
    cat "${MANAGER_LOG}"
    exit 1
fi
echo "      OK (PID ${MANAGER_PID})"

# 3. Arrancar simulador com 3 postos (manutenção de 2s e prob 100% para testar ciclo completo rapidamente)
echo "[3/6] Arrancar simulador_postos_carregamento (3 postos, manutenção 2s, prob 100%)..."
./simulador_postos_carregamento 3 -t 7200 -m 2 -p 100 >"${SIM_LOG}" 2>&1 &
SIM_PID=$!

# Aguardar até surgirem dados, entrada em manutenção e saída de manutenção (máx 15s)
GOT_DATA=0
GOT_ENTER=0
GOT_EXIT=0

for _ in $(seq 1 30); do
    grep -q "\[DADOS\] Energia total fornecida:" "${MANAGER_LOG}" && GOT_DATA=1 || true
    grep -q "\[ALERTA\] Aviso: O posto .* entrou em manutenção\." "${MANAGER_LOG}" && GOT_ENTER=1 || true
    grep -q "\[ALERTA\] Aviso: O posto .* terminou a manutenção\." "${MANAGER_LOG}" && GOT_EXIT=1 || true

    if [[ "${GOT_DATA}" -eq 1 && "${GOT_ENTER}" -eq 1 && "${GOT_EXIT}" -eq 1 ]]; then
        break
    fi
    sleep 0.5
done

if [[ "${GOT_DATA}" -ne 1 || "${GOT_ENTER}" -ne 1 || "${GOT_EXIT}" -ne 1 ]]; then
    echo "FALHA: Eventos esperados não observados (DATA=${GOT_DATA}, ENTER=${GOT_ENTER}, EXIT=${GOT_EXIT})."
    echo "--- manager.log ---"
    cat "${MANAGER_LOG}"
    echo "--- simulator.log ---"
    cat "${SIM_LOG}"
    exit 1
fi
echo "      OK (dados + entrada e saída de manutenção recebidos)"

# 4. Validar que nenhum posto se auto-reportou
echo "[4/6] Validar protocolo de eleição (nenhum posto se auto-reporta)..."
SELF_REPORTS=""
ALERT_COUNT=0
while IFS= read -r line; do
    if [[ "${line}" =~ ^\[POSTO[[:space:]]+([0-9]+)\][[:space:]]+\(Eleito\)[[:space:]]+Enviou[[:space:]]+alerta:.*O[[:space:]]+posto[[:space:]]+([0-9]+) ]]; then
        ALERT_COUNT=$((ALERT_COUNT + 1))
        if [[ "${BASH_REMATCH[1]}" == "${BASH_REMATCH[2]}" ]]; then
            SELF_REPORTS+="${line}"$'\n'
        fi
    fi
done < "${SIM_LOG}"

if [[ "${ALERT_COUNT}" -eq 0 ]]; then
    echo "FALHA: Nenhum registo de envio de alerta encontrado no log do simulador."
    cat "${SIM_LOG}"
    exit 1
fi
if [[ -n "${SELF_REPORTS}" ]]; then
    echo "FALHA: Detetado auto-reporte ilegal:"
    echo "${SELF_REPORTS}"
    exit 1
fi
echo "      OK (${ALERT_COUNT} alertas verificados, zero auto-reportes)"

# 5. Encerrar simulador e gestor via SIGINT e validar limpeza (SHM e unlink dos FIFOs)
echo "[5/6] Encerrar processos via SIGINT e verificar limpeza de SHM e FIFOs..."
kill -INT "${SIM_PID}"
wait "${SIM_PID}"
SIM_PID=""

if ls /dev/shm/wattsync_park_* >/dev/null 2>&1; then
    echo "FALHA: Objetos de Memória Partilhada não foram removidos em /dev/shm."
    exit 1
fi

kill -INT "${MANAGER_PID}"
wait "${MANAGER_PID}"
MANAGER_PID=""

if [[ -e /tmp/pipe_carregamento || -e /tmp/pipe_alertas ]]; then
    echo "FALHA: gestor_energia não removeu os Named Pipes via unlink()."
    exit 1
fi
echo "      OK (SHM e FIFOs removidos)"

# 6. Verificar encerramento automático do simulador quando gestor_energia termina primeiro (EPIPE)
echo "[6/6] Verificar encerramento gracioso por EPIPE quando gestor_energia encerra primeiro..."
./gestor_energia -t 7200 >"${TMP_DIR}/manager2.log" 2>&1 &
MANAGER_PID=$!

for _ in $(seq 1 20); do
    [[ -p /tmp/pipe_carregamento && -p /tmp/pipe_alertas ]] && break
    sleep 0.1
done

./simulador_postos_carregamento 2 -t 7200 -m 2 -p 50 >"${TMP_DIR}/sim2.log" 2>&1 &
SIM_PID=$!
sleep 1.5

kill -INT "${MANAGER_PID}"
wait "${MANAGER_PID}"
MANAGER_PID=""

# O simulador deve detetar EPIPE e terminar sozinho dentro de poucos segundos
EXITED=0
for _ in $(seq 1 30); do
    if ! kill -0 "${SIM_PID}" 2>/dev/null; then
        EXITED=1
        break
    fi
    sleep 0.2
done

if [[ "${EXITED}" -ne 1 ]]; then
    echo "FALHA: simulador não encerrou após desconexão do gestor_energia."
    exit 1
fi
wait "${SIM_PID}" || true
SIM_PID=""

if ls /dev/shm/wattsync_park_* >/dev/null 2>&1; then
    echo "FALHA: SHM residual após encerramento por EPIPE."
    exit 1
fi
echo "      OK"

echo ""
echo "--- Amostra de saída do gestor_energia ---"
head -n 20 "${MANAGER_LOG}"
echo "=== Todos os testes de integração passaram com sucesso! ==="
