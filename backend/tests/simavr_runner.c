/*
 * Generic simavr harness for DriveboardFirmware safety tests.
 *
 * Loads a firmware ELF into a simulated atmega328p and lets the caller:
 *   - drive input pins HIGH on PORTC (limit switches) and PORTD (door/chiller),
 *   - inject raw bytes on the UART RX line (one at a time, spaced out),
 *   - idle for a while before sending (to exercise the serial watchdog),
 * then prints every byte the firmware transmitted on UART0.
 *
 * The duplicate-transmission protocol (each command byte sent twice) is NOT
 * applied here — the Python caller builds the exact byte stream it wants,
 * which keeps this harness a dumb, general transport.
 *
 * Usage:
 *   simavr_runner <firmware.elf> [--portc=B,B] [--portd=B,B]
 *                 [--send=N,N,...] [--idle-cycles=N] [--run-cycles=N]
 *                 [--watch-symbol=NAME] [--empty-buffer-on=FUNC,NTH,DELAY]
 *                 [--null-arg-watch=FUNC] [--pause-before=INDEX,CYCLES]
 *
 * --watch-symbol samples an SRAM symbol (e.g. pwm_duty) every cycle and reports
 * the maximum and final value seen, so internal safety state (like the laser
 * duty being forced to 0) can be asserted.
 *
 * --empty-buffer-on empties the planner's block buffer (tail = head, what a stop
 * does from the stepper ISR) DELAY instructions into the NTH call of FUNC, to
 * land a stop at an exact point of the planner. --null-arg-watch counts calls
 * of FUNC whose first (pointer) argument is NULL. --pause-before holds the
 * line silent for CYCLES before sending byte INDEX of --send.
 *
 * Output (stdout):
 *   OUT: <decimal bytes the firmware transmitted, space separated>
 *   HELLO=<0|1>
 *   SYM <name> max=<n> final=<n>   (only if --watch-symbol given)
 *   REGS DDRC=<n> DDRD=<n> PORTD=<n> NULLCALLS=<n> EMPTIED=<0|1>
 *   STEPS=<n> SPEEDUP=<n> RESTART=<n>   (only if --count-portb given, see
 *   step_max_speedup and step_min_restart)
 *
 * Built and driven by backend/tests/firmware_sim.py; needs libsimavr-dev.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sim_avr.h"
#include "sim_elf.h"
#include "avr_uart.h"
#include "avr_ioport.h"
#include "sim_irq.h"

#define INFO_HELLO 0x7E /* '~' emitted by serial_init() on boot */
#define HELLO_SETTLE_CYCLES 20000 /* 1.25 ms before the first byte is sent */
#define CAP_MAX 65536
#define RX_GAP_CYCLES 4000 /* > one UART byte time at 57600 baud, 16 MHz */
#define MAX_SEND 256
#define MAX_PINS 16

static uint8_t cap[CAP_MAX];
static int cap_len = 0;
static int got_hello = 0;

static long step_edges = 0; /* rising edges on the watched step pin */
static int step_last = 0;
static avr_t *g_avr = NULL;
/* Largest step-to-step speed-up x100, skipping starts from rest */
#define RAMP_GAP_CYCLES 60000
static uint64_t step_prev_cycle = 0, step_prev_interval = 0;
static long step_max_speedup = 0;
/* Shortest step interval straight after a standstill */
static uint64_t step_min_restart = 0;

static void uart_tx_hook(struct avr_irq_t *irq, uint32_t value, void *param) {
    uint8_t byte = value & 0xff;
    if (byte == INFO_HELLO)
        got_hello = 1;
    if (cap_len < CAP_MAX)
        cap[cap_len++] = byte;
}

static void step_pin_hook(struct avr_irq_t *irq, uint32_t value, void *param) {
    int lvl = value & 1;
    if (lvl && !step_last) {
        step_edges++;
        uint64_t now = g_avr->cycle;
        uint64_t interval = step_prev_cycle ? now - step_prev_cycle : 0;
        if (interval && step_prev_interval && step_prev_interval < RAMP_GAP_CYCLES) {
            long speedup = (long)(100 * step_prev_interval / interval);
            if (speedup > step_max_speedup)
                step_max_speedup = speedup;
        }
        if (interval && step_prev_interval >= RAMP_GAP_CYCLES &&
            (!step_min_restart || interval < step_min_restart))
            step_min_restart = interval;
        step_prev_cycle = now;
        step_prev_interval = interval;
    }
    step_last = lvl;
}

/* Level of a watched output pin: whether it was ever driven high, and where it
 * was left. Used for the assist relays, which have no SRAM state of their own. */
static int pin_ever_high = 0, pin_final = 0;

static void level_pin_hook(struct avr_irq_t *irq, uint32_t value, void *param) {
    pin_final = value & 1;
    if (pin_final)
        pin_ever_high = 1;
}

struct pinset {
    char port;
    int bit;
};

static int parse_ints(const char *s, int *out, int max) {
    int n = 0;
    while (s && *s && n < max) {
        out[n++] = (int)strtol(s, (char **)&s, 10);
        if (*s == ',')
            s++;
        else
            break;
    }
    return n;
}

static const char *opt_val(const char *arg, const char *key) {
    size_t klen = strlen(key);
    if (strncmp(arg, key, klen) == 0)
        return arg + klen;
    return NULL;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <firmware.elf> [opts]\n", argv[0]);
        return 2;
    }

    int portc_bits[MAX_PINS], portd_bits[MAX_PINS];
    int n_portc = 0, n_portd = 0;
    int send_bytes[MAX_SEND];
    int n_send = 0;
    long idle_cycles = 0;
    long run_cycles = 40000000L; /* ~2.5s at 16 MHz */
    const char *watch_name = NULL;
    int count_portb_bit = -1; /* count rising edges on this PORTB pin (step pin) */
    long portc_delay = 0;     /* apply PORTC pins this many cycles after hello */
    char watch_pin_port = 0;  /* watch the level of this output pin, e.g. D,4 */
    int watch_size_opt = 0;   /* byte width of the watched symbol, default 1 */
    int watch_pin_bit = -1;
    const char *empty_func = NULL; /* --empty-buffer-on */
    long empty_nth = 1, empty_delay = 0;
    const char *null_func = NULL; /* --null-arg-watch */
    long pause_index = -1, pause_cycles = 0; /* --pause-before */

    for (int i = 2; i < argc; i++) {
        const char *v;
        if ((v = opt_val(argv[i], "--portc=")))
            n_portc = parse_ints(v, portc_bits, MAX_PINS);
        else if ((v = opt_val(argv[i], "--portd=")))
            n_portd = parse_ints(v, portd_bits, MAX_PINS);
        else if ((v = opt_val(argv[i], "--send=")))
            n_send = parse_ints(v, send_bytes, MAX_SEND);
        else if ((v = opt_val(argv[i], "--idle-cycles=")))
            idle_cycles = strtol(v, NULL, 10);
        else if ((v = opt_val(argv[i], "--run-cycles=")))
            run_cycles = strtol(v, NULL, 10);
        else if ((v = opt_val(argv[i], "--watch-symbol=")))
            watch_name = v;
        else if ((v = opt_val(argv[i], "--watch-size=")))
            watch_size_opt = (int)strtol(v, NULL, 10);
        else if ((v = opt_val(argv[i], "--count-portb=")))
            count_portb_bit = (int)strtol(v, NULL, 10);
        else if ((v = opt_val(argv[i], "--portc-delay=")))
            portc_delay = strtol(v, NULL, 10);
        else if ((v = opt_val(argv[i], "--empty-buffer-on="))) {
            static char name[64];
            const char *c = strchr(v, ',');
            size_t n = c ? (size_t)(c - v) : strlen(v);
            if (n >= sizeof(name))
                n = sizeof(name) - 1;
            memcpy(name, v, n);
            name[n] = 0;
            empty_func = name;
            if (c) {
                empty_nth = strtol(c + 1, (char **)&c, 10);
                if (*c == ',')
                    empty_delay = strtol(c + 1, NULL, 10);
            }
        }
        else if ((v = opt_val(argv[i], "--pause-before="))) {
            char *c;
            pause_index = strtol(v, &c, 10);
            if (*c == ',')
                pause_cycles = strtol(c + 1, NULL, 10);
        }
        else if ((v = opt_val(argv[i], "--null-arg-watch=")))
            null_func = v;
        else if ((v = opt_val(argv[i], "--watch-pin="))) {
            /* form: <port letter>,<bit> e.g. D,4 */
            watch_pin_port = v[0];
            watch_pin_bit = (v[1] == ',') ? (int)strtol(v + 2, NULL, 10) : -1;
        }
        else
            fprintf(stderr, "WARN: ignoring unknown arg %s\n", argv[i]);
    }

    elf_firmware_t f;
    memset(&f, 0, sizeof(f));
    if (elf_read_firmware(argv[1], &f) != 0) {
        fprintf(stderr, "ERROR: cannot read ELF %s\n", argv[1]);
        return 2;
    }

    avr_t *avr = avr_make_mcu_by_name("atmega328p");
    if (!avr)
        avr = avr_make_mcu_by_name("atmega328");
    if (!avr) {
        fprintf(stderr, "ERROR: atmega328p core not in simavr\n");
        return 2;
    }
    avr_init(avr);
    g_avr = avr;
    avr->frequency = 16000000;
    avr_load_firmware(avr, &f);

    avr_irq_t *uart_tx = avr_io_getirq(avr, AVR_IOCTL_UART_GETIRQ('0'), UART_IRQ_OUTPUT);
    avr_irq_t *uart_rx = avr_io_getirq(avr, AVR_IOCTL_UART_GETIRQ('0'), UART_IRQ_INPUT);
    if (!uart_tx || !uart_rx) {
        fprintf(stderr, "ERROR: no UART0 irqs\n");
        return 2;
    }
    avr_irq_register_notify(uart_tx, uart_tx_hook, NULL);

    if (count_portb_bit >= 0)
        avr_irq_register_notify(
            avr_io_getirq(avr, AVR_IOCTL_IOPORT_GETIRQ('B'), count_portb_bit),
            step_pin_hook, NULL);

    if (watch_pin_bit >= 0)
        avr_irq_register_notify(
            avr_io_getirq(avr, AVR_IOCTL_IOPORT_GETIRQ(watch_pin_port), watch_pin_bit),
            level_pin_hook, NULL);

    /* Resolve a watched SRAM symbol (e.g. pwm_duty) to its data-space address. */
    int watch_addr = -1;
    long watch_max = 0, watch_final = 0;
    /* Width of the watched variable. A uint8_t reads as one byte, but a
     * uint32_t like adjusted_rate needs all four or only its low byte shows. */
    int watch_width = 1;
    if (watch_name) {
        for (uint32_t s = 0; s < f.symbolcount; s++) {
            if (strcmp(f.symbol[s]->symbol, watch_name) == 0) {
                watch_addr = f.symbol[s]->addr & 0xffff; /* strip 0x800000 data offset */
                if (watch_size_opt > 0)
                    watch_width = watch_size_opt;
                break;
            }
        }
        if (watch_addr < 0) {
            fprintf(stderr, "ERROR: symbol %s not found\n", watch_name);
            return 2;
        }
    }

    /* a missing symbol is an error, so an inlined probe fails loudly */
    long empty_pc = -1, null_pc = -1;
    int head_addr = -1, tail_addr = -1;
    for (uint32_t s = 0; s < f.symbolcount; s++) {
        const char *nm = f.symbol[s]->symbol;
        if (empty_func && strcmp(nm, empty_func) == 0)
            empty_pc = f.symbol[s]->addr;
        if (null_func && strcmp(nm, null_func) == 0)
            null_pc = f.symbol[s]->addr;
        if (strcmp(nm, "block_buffer_head") == 0)
            head_addr = f.symbol[s]->addr & 0xffff;
        if (strcmp(nm, "block_buffer_tail") == 0)
            tail_addr = f.symbol[s]->addr & 0xffff;
    }
    if ((empty_func && (empty_pc < 0 || head_addr < 0 || tail_addr < 0)) || (null_func && null_pc < 0)) {
        fprintf(stderr, "ERROR: planner probe symbol not found\n");
        return 2;
    }
    long empty_calls = 0, empty_at = -1, null_calls = 0;
    int emptied = 0;

    int portd_applied = 0;
    int portc_applied = 0;
    int send_idx = 0;
    long next_send_cycle = -1;
    long hello_cycle = -1;

    for (long i = 0; i < run_cycles; i++) {
        int state = avr_run(avr);
        if (state == cpu_Done || state == cpu_Crashed) {
            fprintf(stderr, "ERROR: cpu stopped (state %d)\n", state);
            break;
        }
        if (empty_pc >= 0 && (long)avr->pc == empty_pc && ++empty_calls == empty_nth)
            empty_at = i + empty_delay;
        if (empty_at >= 0 && !emptied && i >= empty_at) {
            avr->data[tail_addr] = avr->data[head_addr];
            emptied = 1;
        }
        /* avr-gcc passes the first pointer argument in r24:r25 */
        if (null_pc >= 0 && (long)avr->pc == null_pc && avr->data[24] == 0 && avr->data[25] == 0)
            null_calls++;
        if (watch_addr >= 0) {
            long v = 0;
            for (int b = 0; b < watch_width; b++)
                v |= (long)avr->data[watch_addr + b] << (8 * b);
            if (v > watch_max)
                watch_max = v;
            watch_final = v;
        }
        if (!got_hello)
            continue;
        if (hello_cycle < 0) {
            hello_cycle = i;
            /* simavr fires the watchdog once just after boot, a real host
             * answers the hello milliseconds later anyway */
            next_send_cycle = i + HELLO_SETTLE_CYCLES + idle_cycles;
        }
        /* PORTD (door/chiller) pins applied right after boot. */
        if (!portd_applied) {
            for (int p = 0; p < n_portd; p++)
                avr_raise_irq(
                    avr_io_getirq(avr, AVR_IOCTL_IOPORT_GETIRQ('D'), portd_bits[p]), 1);
            portd_applied = 1;
        }
        /* PORTC (limit) pins applied after the optional delay, so a limit can
         * be tripped mid-move rather than only at boot. */
        if (!portc_applied && i >= hello_cycle + portc_delay) {
            for (int p = 0; p < n_portc; p++)
                avr_raise_irq(
                    avr_io_getirq(avr, AVR_IOCTL_IOPORT_GETIRQ('C'), portc_bits[p]), 1);
            portc_applied = 1;
        }
        /* Feed the raw byte stream, one byte per RX_GAP window. */
        if (send_idx < n_send && i >= next_send_cycle) {
            avr_raise_irq(uart_rx, send_bytes[send_idx] & 0xff);
            send_idx++;
            next_send_cycle = i + RX_GAP_CYCLES + (send_idx == pause_index ? pause_cycles : 0);
        }
    }

    printf("OUT:");
    for (int i = 0; i < cap_len; i++)
        printf(" %d", cap[i]);
    printf("\n");
    printf("HELLO=%d\n", got_hello);
    if (watch_name)
        printf("SYM %s max=%ld final=%ld\n", watch_name, watch_max, watch_final);
    if (count_portb_bit >= 0)
        printf("STEPS=%ld\nSPEEDUP=%ld\nRESTART=%llu\n", step_edges, step_max_speedup,
               (unsigned long long)step_min_restart);
    if (watch_pin_bit >= 0)
        printf("PIN %c%d everhigh=%d final=%d\n", watch_pin_port, watch_pin_bit,
               pin_ever_high, pin_final);
    /* data-space addresses of DDRC, DDRD and PORTD on the atmega328p */
    printf("REGS DDRC=%d DDRD=%d PORTD=%d NULLCALLS=%ld EMPTIED=%d\n", avr->data[0x27],
           avr->data[0x2a], avr->data[0x2b], null_calls, emptied);
    return 0;
}
