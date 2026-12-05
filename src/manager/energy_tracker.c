/**
 * @file energy_tracker.c
 * @brief Implementação do cálculo de energia simulada e rastreio de potência instantânea.
 *
 * Fórmula física aplicada (conforme secção 2.1 do enunciado):
 *   energia_kWh_simulada = potencia_kW * (tempo_decorrido_real_h) * fator_tempo_simulado
 *
 * Exemplo de verificação:
 *   fator = 1440 (24 h_simuladas / min_real), potencia = 100 kW, tempo = 1 min (60 000 ms):
 *   100 * (60000 / 3600000) * 1440 = 100 * (1/60) * 1440 = 2400 kWh_simulados.
 */

#include "energy_tracker.h"

#include <stdio.h>
#include <string.h>

/**
 * @brief Calcula a diferença temporal em segundos entre `later` e `earlier`.
 */
static double timespec_diff_sec(const struct timespec *later, const struct timespec *earlier) {
    double sec = (double)(later->tv_sec - earlier->tv_sec);
    double nsec = (double)(later->tv_nsec - earlier->tv_nsec) / 1e9;
    return sec + nsec;
}

/**
 * @brief Recalcula a potência instantânea total somando todos os postos ativos.
 */
static void recompute_total_power(EnergyTracker *tracker) {
    int sum_kw = 0;
    size_t i;

    for (i = 0; i < MAX_TRACKED_STATIONS; i++) {
        if (tracker->stations[i].active && tracker->stations[i].current_power_kw > 0) {
            sum_kw += tracker->stations[i].current_power_kw;
        }
    }

    tracker->current_total_power_kw = sum_kw;
}

/**
 * @brief Localiza o registo de um posto pelo PID ou aloca uma entrada livre/inativa.
 */
static TrackedStation *find_or_alloc_station(EnergyTracker *tracker, pid_t pid) {
    TrackedStation *free_slot = NULL;
    size_t i;

    for (i = 0; i < MAX_TRACKED_STATIONS; i++) {
        if (tracker->stations[i].pid == pid) {
            return &tracker->stations[i];
        }
        if (free_slot == NULL && tracker->stations[i].pid == 0) {
            free_slot = &tracker->stations[i];
        }
    }

    /* Se a tabela estiver cheia de PIDs antigos inativos, reutiliza o primeiro inativo */
    if (free_slot == NULL) {
        for (i = 0; i < MAX_TRACKED_STATIONS; i++) {
            if (!tracker->stations[i].active) {
                free_slot = &tracker->stations[i];
                break;
            }
        }
    }

    if (free_slot != NULL) {
        free_slot->pid = pid;
        free_slot->current_power_kw = 0;
        free_slot->active = false;
    }

    return free_slot;
}

void energy_tracker_init(EnergyTracker *tracker, double time_scale) {
    if (tracker == NULL) {
        return;
    }

    memset(tracker, 0, sizeof(*tracker));
    tracker->time_scale = time_scale;
}

bool energy_tracker_process_reading(EnergyTracker *tracker,
                                    const PowerMessage *msg,
                                    const struct timespec *now) {
    TrackedStation *slot;

    if (tracker == NULL || msg == NULL || now == NULL) {
        return false;
    }

    /* Expira postos obsoletos antes de atualizar a soma instantânea */
    (void)energy_tracker_expire_stale(tracker, now);

    slot = find_or_alloc_station(tracker, msg->station_pid);

    if (msg->power_kw <= 0) {
        /* Potência zero indica fim de carregamento ou entrada em manutenção:
         * não soma energia e remove a contribuição instantânea do posto. */
        if (slot != NULL) {
            slot->current_power_kw = 0;
            slot->last_seen = *now;
            slot->active = false;
        }
        recompute_total_power(tracker);
        return false;
    }

    /* Integração de energia fornecida neste intervalo em kWh simulados */
    if (msg->duration_ms > 0) {
        double real_hours = (double)msg->duration_ms / 3600000.0;
        double simulated_hours = real_hours * tracker->time_scale;
        double delta_kwh = (double)msg->power_kw * simulated_hours;
        tracker->total_energy_kwh += delta_kwh;
    }

    if (slot != NULL) {
        slot->current_power_kw = msg->power_kw;
        slot->last_seen = *now;
        slot->active = true;
    }

    tracker->total_readings++;
    recompute_total_power(tracker);
    return true;
}

void energy_tracker_mark_station_inactive(EnergyTracker *tracker, pid_t station_pid) {
    size_t i;

    if (tracker == NULL || station_pid <= 0) {
        return;
    }

    for (i = 0; i < MAX_TRACKED_STATIONS; i++) {
        if (tracker->stations[i].pid == station_pid) {
            tracker->stations[i].current_power_kw = 0;
            tracker->stations[i].active = false;
            recompute_total_power(tracker);
            return;
        }
    }
}

int energy_tracker_expire_stale(EnergyTracker *tracker, const struct timespec *now) {
    int expired = 0;
    size_t i;

    if (tracker == NULL || now == NULL) {
        return 0;
    }

    for (i = 0; i < MAX_TRACKED_STATIONS; i++) {
        if (tracker->stations[i].active) {
            double age_sec = timespec_diff_sec(now, &tracker->stations[i].last_seen);
            if (age_sec > STATION_TIMEOUT_SEC) {
                tracker->stations[i].current_power_kw = 0;
                tracker->stations[i].active = false;
                expired++;
            }
        }
    }

    if (expired > 0) {
        recompute_total_power(tracker);
    }

    return expired;
}

void energy_tracker_format_energy(double total_kwh, char *out_buf, size_t out_size) {
    if (out_buf == NULL || out_size == 0) {
        return;
    }

    if (total_kwh >= 1000000.0) {
        (void)snprintf(out_buf, out_size, "%.3f GWh", total_kwh / 1000000.0);
    } else if (total_kwh >= 1000.0) {
        (void)snprintf(out_buf, out_size, "%.2f MWh", total_kwh / 1000.0);
    } else {
        (void)snprintf(out_buf, out_size, "%.2f kWh", total_kwh);
    }
}
