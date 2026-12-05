/**
 * @file test_unit.c
 * @brief Suite de testes unitários para os módulos de domínio e sincronização do WattSync.
 *
 * Verifica:
 *  1. Exatidão física do cálculo de energia simulada (incluindo os exemplos do enunciado);
 *  2. Rastreio de potência instantânea agregada, desativação e expiração de postos;
 *  3. Protocolo de eleição do irmão na Memória Partilhada (incluindo casos limite);
 *  4. Validação rigorosa de argumentos CLI.
 */

#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "cli_config.h"
#include "common.h"
#include "energy_tracker.h"
#include "protocol.h"
#include "shared_state.h"

#define ASSERT_NEAR(actual, expected, eps) \
    assert(fabs((actual) - (expected)) <= (eps))

static void test_energy_math_pdf_examples(void) {
    EnergyTracker tracker;
    struct timespec t0 = { .tv_sec = 100, .tv_nsec = 0 };
    struct timespec t1 = { .tv_sec = 101, .tv_nsec = 0 };
    struct timespec t_stale = { .tv_sec = 110, .tv_nsec = 0 };
    PowerMessage msg;
    char fmt_buf[64];

    /* Exemplo 1 do enunciado: 2 kW durante 3 horas (sem aceleração) = 6 kWh */
    energy_tracker_init(&tracker, 1.0);
    msg = (PowerMessage){ .station_pid = 100, .power_kw = 2, .duration_ms = 3 * 3600 * 1000 };
    assert(energy_tracker_process_reading(&tracker, &msg, &t0) == true);
    ASSERT_NEAR(tracker.total_energy_kwh, 6.0, 1e-6);
    assert(tracker.current_total_power_kw == 2);

    /* Exemplo 2 do enunciado: fator 24 h_sim / min_real (= 1440 h_sim / h_real),
     * 100 kW durante 1 min real (60 000 ms) = 2400 kWh simulados */
    energy_tracker_init(&tracker, 1440.0);
    msg = (PowerMessage){ .station_pid = 100, .power_kw = 100, .duration_ms = 60000 };
    assert(energy_tracker_process_reading(&tracker, &msg, &t0) == true);
    ASSERT_NEAR(tracker.total_energy_kwh, 2400.0, 1e-6);
    assert(tracker.current_total_power_kw == 100);

    /* Exemplo 1 de escala (1h real = 24h sim): 100 kW durante 1h real = 2400 kWh */
    energy_tracker_init(&tracker, 24.0);
    msg = (PowerMessage){ .station_pid = 100, .power_kw = 100, .duration_ms = 3600000 };
    assert(energy_tracker_process_reading(&tracker, &msg, &t0) == true);
    ASSERT_NEAR(tracker.total_energy_kwh, 2400.0, 1e-6);

    /* Agregação multi-posto + desativação + expiração */
    energy_tracker_init(&tracker, 1440.0);
    msg = (PowerMessage){ .station_pid = 100, .power_kw = 100, .duration_ms = 1000 };
    assert(energy_tracker_process_reading(&tracker, &msg, &t0) == true);
    msg = (PowerMessage){ .station_pid = 101, .power_kw = 150, .duration_ms = 1000 };
    assert(energy_tracker_process_reading(&tracker, &msg, &t0) == true);
    msg = (PowerMessage){ .station_pid = 102, .power_kw = 50, .duration_ms = 1000 };
    assert(energy_tracker_process_reading(&tracker, &msg, &t0) == true);
    assert(tracker.current_total_power_kw == 300);

    /* Posto 102 envia 0 kW: não deve somar energia nem devolver true, mas baixa potência */
    double energy_before = tracker.total_energy_kwh;
    msg = (PowerMessage){ .station_pid = 102, .power_kw = 0, .duration_ms = 0 };
    assert(energy_tracker_process_reading(&tracker, &msg, &t1) == false);
    ASSERT_NEAR(tracker.total_energy_kwh, energy_before, 1e-9);
    assert(tracker.current_total_power_kw == 250);

    /* Posto 101 marcado inativo por alerta de manutenção */
    energy_tracker_mark_station_inactive(&tracker, 101);
    assert(tracker.current_total_power_kw == 100);

    /* Posto 100 expira após > STATION_TIMEOUT_SEC sem leituras */
    assert(energy_tracker_expire_stale(&tracker, &t_stale) == 1);
    assert(tracker.current_total_power_kw == 0);

    /* Formatação automática de unidades */
    energy_tracker_format_energy(525.5, fmt_buf, sizeof(fmt_buf));
    assert(strcmp(fmt_buf, "525.50 kWh") == 0);

    energy_tracker_format_energy(2400.0, fmt_buf, sizeof(fmt_buf));
    assert(strcmp(fmt_buf, "2.40 MWh") == 0);

    energy_tracker_format_energy(2400000.0, fmt_buf, sizeof(fmt_buf));
    assert(strcmp(fmt_buf, "2.400 GWh") == 0);

    printf("[PASS] test_energy_math_pdf_examples\n");
}

static void test_election_protocol_all_cases(void) {
    SharedParkState shm;
    PendingMaintenanceEvent claimed[8];
    int count;

    assert(shared_state_init_in_place(&shm, 3) == 0);
    assert(shared_state_register_station(&shm, 0, 100) == 0);
    assert(shared_state_register_station(&shm, 1, 101) == 0);
    assert(shared_state_register_station(&shm, 2, 102) == 0);
    assert(shared_state_mark_all_spawned(&shm) == 0);

    /* Caso 1 (Secção 5 do enunciado): 102 entra em manutenção -> eleito é 100 */
    assert(shared_state_transition(&shm, 2, STATION_STATE_MAINTENANCE,
                                   true, MAINT_EVENT_ENTER) == 0);
    assert(shared_state_find_elected_reporter(&shm, 102) == 100);
    assert(shared_state_claim_elected_events(&shm, 102, claimed, 8) == 0);
    assert(shared_state_claim_elected_events(&shm, 101, claimed, 8) == 0);

    count = shared_state_claim_elected_events(&shm, 100, claimed, 8);
    assert(count == 1);
    assert(claimed[0].target_pid == 102);
    assert(claimed[0].type == MAINT_EVENT_ENTER);

    /* Garantia de não duplicação */
    assert(shared_state_claim_elected_events(&shm, 100, claimed, 8) == 0);

    /* Caso 2: 102 sai de manutenção -> eleito continua a ser 100 (e não 102) */
    assert(shared_state_transition(&shm, 2, STATION_STATE_ACTIVE,
                                   true, MAINT_EVENT_EXIT) == 0);
    assert(shared_state_claim_elected_events(&shm, 102, claimed, 8) == 0);
    assert(shared_state_claim_elected_events(&shm, 101, claimed, 8) == 0);

    count = shared_state_claim_elected_events(&shm, 100, claimed, 8);
    assert(count == 1);
    assert(claimed[0].target_pid == 102);
    assert(claimed[0].type == MAINT_EVENT_EXIT);

    /* Caso 3: 100 (o menor PID!) entra em manutenção -> eleito passa a ser 101 */
    assert(shared_state_transition(&shm, 0, STATION_STATE_MAINTENANCE,
                                   true, MAINT_EVENT_ENTER) == 0);
    assert(shared_state_claim_elected_events(&shm, 100, claimed, 8) == 0);
    assert(shared_state_claim_elected_events(&shm, 102, claimed, 8) == 0);

    count = shared_state_claim_elected_events(&shm, 101, claimed, 8);
    assert(count == 1);
    assert(claimed[0].target_pid == 100);
    assert(claimed[0].type == MAINT_EVENT_ENTER);

    /* Caso 4 (Caso limite crítico): 100 sai de manutenção!
     * 100 volta a ser ATIVO e tem o menor PID global, mas NÃO pode reportar a si próprio.
     * Quem tem de reportar a saída de 100 é o irmão ativo de menor PID != 100 => 101! */
    assert(shared_state_transition(&shm, 0, STATION_STATE_ACTIVE,
                                   true, MAINT_EVENT_EXIT) == 0);
    assert(shared_state_claim_elected_events(&shm, 100, claimed, 8) == 0);
    assert(shared_state_claim_elected_events(&shm, 102, claimed, 8) == 0);

    count = shared_state_claim_elected_events(&shm, 101, claimed, 8);
    assert(count == 1);
    assert(claimed[0].target_pid == 100);
    assert(claimed[0].type == MAINT_EVENT_EXIT);

    /* Caso 5: Failover quando o eleito 100 termina antes de reclamar o evento de 102 */
    assert(shared_state_transition(&shm, 2, STATION_STATE_MAINTENANCE,
                                   true, MAINT_EVENT_ENTER) == 0);
    assert(shared_state_mark_terminated_by_pid(&shm, 100) == 0);

    count = shared_state_claim_elected_events(&shm, 101, claimed, 8);
    assert(count == 1);
    assert(claimed[0].target_pid == 102);
    assert(claimed[0].type == MAINT_EVENT_ENTER);

    shared_state_destroy_sync(&shm);

    /* Caso 6: Parque com apenas N=1 posto não acumula eventos irreclamáveis */
    assert(shared_state_init_in_place(&shm, 1) == 0);
    assert(shared_state_register_station(&shm, 0, 500) == 0);
    assert(shared_state_transition(&shm, 0, STATION_STATE_MAINTENANCE,
                                   true, MAINT_EVENT_ENTER) == 0);
    assert(shm.pending_count == 0);
    shared_state_destroy_sync(&shm);

    printf("[PASS] test_election_protocol_all_cases\n");
}

static void test_cli_validation(void) {
    ManagerConfig mcfg;
    SimulatorConfig scfg;

    /* Gestor: omissão e opções válidas */
    char *m_default[] = { "gestor_energia" };
    assert(parse_manager_args(1, m_default, &mcfg) == 0);
    ASSERT_NEAR(mcfg.time_scale, DEFAULT_TIME_SCALE, 1e-9);
    assert(!mcfg.show_help);

    char *m_custom[] = { "gestor_energia", "-t", "24" };
    assert(parse_manager_args(3, m_custom, &mcfg) == 0);
    ASSERT_NEAR(mcfg.time_scale, 24.0, 1e-9);

    char *m_bad[] = { "gestor_energia", "-t", "-10" };
    assert(parse_manager_args(3, m_bad, &mcfg) == -1);

    /* Simulador: argumentos válidos e inválidos */
    char *s_valid[] = { "simulador_postos_carregamento", "3", "-t", "24", "-m", "5", "-p", "80" };
    assert(parse_simulator_args(8, s_valid, &scfg) == 0);
    assert(scfg.num_stations == 3);
    ASSERT_NEAR(scfg.time_scale, 24.0, 1e-9);
    assert(scfg.maint_sec == 5);
    assert(scfg.maint_prob_pct == 80);

    char *s_missing_n[] = { "simulador_postos_carregamento" };
    assert(parse_simulator_args(1, s_missing_n, &scfg) == -1);

    char *s_zero_n[] = { "simulador_postos_carregamento", "0" };
    assert(parse_simulator_args(2, s_zero_n, &scfg) == -1);

    char *s_alpha_n[] = { "simulador_postos_carregamento", "abc" };
    assert(parse_simulator_args(2, s_alpha_n, &scfg) == -1);

    char *s_huge_n[] = { "simulador_postos_carregamento", "999" };
    assert(parse_simulator_args(2, s_huge_n, &scfg) == -1);

    printf("[PASS] test_cli_validation\n");
}

int main(void) {
    printf("=== WattSync :: Testes Unitários ===\n");
    test_energy_math_pdf_examples();
    test_election_protocol_all_cases();
    test_cli_validation();
    printf("=== Todos os testes unitários passaram! ===\n");
    return 0;
}
