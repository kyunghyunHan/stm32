#define _POSIX_C_SOURCE 200809L
#include "display.h"
#include "gpio.h"

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

enum { WAITING, PLAYING, GAME_OVER, CLEARED };
enum { SOUND_START, SOUND_CRASH, SOUND_OVER, SOUND_CLEAR };
enum { CALIBRATION_SAMPLES = 32, BUTTON_SAMPLES = 3 };

_Static_assert(SENSOR_AXIS >= 0 && SENSOR_AXIS <= 2, "Invalid SENSOR_AXIS");
_Static_assert(SENSOR_SIGN == 1 || SENSOR_SIGN == -1, "Invalid SENSOR_SIGN");
_Static_assert(BUZZER_PWM == 0 || BUZZER_PWM == 1, "Invalid BUZZER_PWM");

typedef struct {
    uint8_t obstacles[HEIGHT];
    int lane;
    unsigned tick;
    int state;
    unsigned lives;
    bool walk;
    uint64_t immune_until;
} Game;

typedef struct {
    pthread_mutex_t mutex;
    pthread_mutex_t i2c;
    pthread_cond_t frame_ready;
    pthread_cond_t sound_ready;
    Game game;
    unsigned frame;
    bool finish;
    bool stop;
    bool failed;
    bool start;
    bool calibrated;
    bool hardware;
    bool demo;
    bool tty;
    int sensor;
    int direction;
    int keys[16];
    unsigned key_head;
    unsigned key_count;
    int sounds[16];
    unsigned sound_head;
    unsigned sound_count;
    Display lcd[LCD_COUNT];
    Gpio gpio;
} App;

static volatile sig_atomic_t interrupted;

static void on_signal(int signal_number)
{
    (void)signal_number;
    interrupted = 1;
}

static void stop_locked(App *app)
{
    app->stop = true;
    pthread_cond_broadcast(&app->frame_ready);
    pthread_cond_broadcast(&app->sound_ready);
}

static bool stopping(App *app)
{
    pthread_mutex_lock(&app->mutex);
    bool stop = app->stop;
    pthread_mutex_unlock(&app->mutex);
    return stop;
}

static void fail(App *app, const char *operation, int error)
{
    fprintf(stderr, "%s: %s\n", operation, strerror(error));
    pthread_mutex_lock(&app->mutex);
    app->failed = true;
    stop_locked(app);
    pthread_mutex_unlock(&app->mutex);
}

static void *sensor_thread(void *context)
{
    App *app = context;
    int total = 0;
    unsigned count = 0;
    int direction = 0;
    double filtered = 0;

    while (!stopping(app)) {
        if (app->hardware) {
            int sample;
            pthread_mutex_lock(&app->i2c);
            int result = adxl_read_axis(app->sensor, ADXL345_ADDR, SENSOR_AXIS, &sample);
            int error = errno;
            pthread_mutex_unlock(&app->i2c);
            if (result < 0) {
                fail(app, "ADXL345", error);
                break;
            }
            if (count < CALIBRATION_SAMPLES) {
                total += sample;
                ++count;
            } else {
                // 영점 보정 후 저역 통과 필터와 진입·해제 임계값을 적용한다.
                double tilt = (sample - total / (double)count) * SENSOR_SIGN;
                filtered += 0.25 * (tilt - filtered);
                if (filtered >= TILT_ON)
                    direction = 1;
                else if (filtered <= -TILT_ON)
                    direction = -1;
                else if ((direction > 0 && filtered <= TILT_OFF) ||
                         (direction < 0 && filtered >= -TILT_OFF))
                    direction = 0;
            }
            pthread_mutex_lock(&app->mutex);
            app->calibrated = count == CALIBRATION_SAMPLES;
            app->direction = direction;
            pthread_mutex_unlock(&app->mutex);
        }
        sleep_ms(SENSOR_PERIOD_MS);
    }
    return NULL;
}

static void move_penguin(Game *game, int direction)
{
    int lane = game->lane + direction;
    if (lane >= 0 && lane < WIDTH)
        game->lane = lane;
}

static void advance_obstacles(Game *game)
{
    static const uint8_t spawn_masks[] = {
        1u << 0, (1u << 2) | (1u << 3), 1u << 1, 1u << 3,
        (1u << 1) | (1u << 2), 1u << 0, 1u << 3, 1u << 2,
    };
    ++game->tick;
    memmove(game->obstacles + 1, game->obstacles, HEIGHT - 1);
    game->obstacles[0] = 0;
    if (game->tick % 4 == 0 && game->tick + HEIGHT - 1 < JOURNEY_STEPS) {
        unsigned index = (game->tick / 4 - 1) % sizeof spawn_masks;
        game->obstacles[0] = spawn_masks[index];
    }
}

static void queue_sound(App *app, int sound)
{
    unsigned capacity = sizeof app->sounds / sizeof app->sounds[0];
    if (app->sound_count == capacity)
        return;
    app->sounds[(app->sound_head + app->sound_count) % capacity] = sound;
    ++app->sound_count;
    pthread_cond_signal(&app->sound_ready);
}

static uint64_t monotonic_us(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000 + (unsigned long)now.tv_nsec / 1000;
}

static void check_collision(App *app, uint64_t now)
{
    Game *game = &app->game;
    unsigned bit = 1u << game->lane;
    if (!(game->obstacles[HEIGHT - 1] & bit))
        return;

    // 접촉한 장애물을 제거해 다음 갱신에서 같은 장애물이 다시 판정되지 않는다.
    game->obstacles[HEIGHT - 1] &= (uint8_t)~bit;
    if (now < game->immune_until)
        return;
    game->immune_until = now + INVINCIBLE_MS;
    --game->lives;
    queue_sound(app, SOUND_CRASH);
    if (!game->lives) {
        game->state = GAME_OVER;
        queue_sound(app, SOUND_OVER);
    }
}

static unsigned blue_duty(const Game *game)
{
    if (game->state == WAITING)
        return 0;
    unsigned progress = (unsigned)((uint64_t)game->tick * 100 / JOURNEY_STEPS);
    return progress < 5 ? 5 : progress;
}

static int movement_input(App *app, unsigned demo_round)
{
    if (app->key_count) {
        unsigned capacity = sizeof app->keys / sizeof app->keys[0];
        int direction = app->keys[app->key_head];
        app->key_head = (app->key_head + 1) % capacity;
        --app->key_count;
        return direction;
    }
    if (app->demo && demo_round) {
        unsigned upcoming = app->game.obstacles[HEIGHT - 2];
        if (upcoming & (1u << app->game.lane)) {
            for (int lane = 0; lane < WIDTH; ++lane)
                if (!(upcoming & (1u << lane)))
                    return lane < app->game.lane ? -1 : 1;
        }
    }
    return app->direction;
}

static void *game_thread(void *context)
{
    App *app = context;
    unsigned demo_round = 0;
    uint64_t demo_time = 0;
    uint64_t next_obstacle = 0, next_move = 0, next_walk = 0;
    for (;;) {
        sleep_ms(app->demo ? 2 : 10);
        uint64_t now = monotonic_us() / 1000;
        if (app->demo) {
            demo_time += 10;
            now = demo_time;
        }
        pthread_mutex_lock(&app->mutex);
        if (app->stop || app->finish) {
            pthread_mutex_unlock(&app->mutex);
            return NULL;
        }

        Game *game = &app->game;
        bool changed = false;
        if (app->start && app->calibrated && game->state != PLAYING) {
            *game = (Game){ .state = PLAYING, .lives = LIFE_LED_COUNT };
            next_obstacle = now + GAME_PERIOD_MS;
            next_move = now;
            next_walk = now + WALK_PERIOD_MS;
            app->start = false;
            queue_sound(app, SOUND_START);
            changed = true;
        } else if (game->state == PLAYING) {
            // 이동 입력과 걷기 프레임의 주기는 장애물 갱신과 독립적이다.
            if (now >= next_move) {
                int lane = game->lane;
                move_penguin(game, movement_input(app, demo_round));
                next_move = now + MOVE_PERIOD_MS;
                changed = lane != game->lane;
                if (changed)
                    check_collision(app, now);
            }
            if (game->state == PLAYING && now >= next_obstacle) {
                advance_obstacles(game);
                next_obstacle += GAME_PERIOD_MS;
                if (next_obstacle <= now)
                    next_obstacle = now + GAME_PERIOD_MS;
                check_collision(app, now);
                if (game->state == PLAYING && game->tick == JOURNEY_STEPS) {
                    game->state = CLEARED;
                    queue_sound(app, SOUND_CLEAR);
                }
                changed = true;
            }
            if (game->state == PLAYING && now >= next_walk) {
                game->walk = !game->walk;
                next_walk = now + WALK_PERIOD_MS;
                changed = true;
            }
            if (game->state != PLAYING) {
                app->key_head = 0;
                app->key_count = 0;
                if (app->demo && game->state == GAME_OVER && !demo_round) {
                    ++demo_round;
                    app->start = true;
                } else if (app->demo) {
                    app->finish = true;
                }
            }
        } else if (app->demo) {
            app->start = true;
        }
        if (changed) {
            ++app->frame;
            pthread_cond_signal(&app->frame_ready);
        }
        pthread_mutex_unlock(&app->mutex);
    }
}

static void compose(const Game *game, uint8_t screen[HEIGHT][WIDTH])
{
    for (unsigned y = 0; y < HEIGHT; ++y)
        for (unsigned x = 0; x < WIDTH; ++x)
            screen[y][x] = game->obstacles[y] & (1u << x) ? OBSTACLE : EMPTY;
    if (game->state == PLAYING)
        screen[HEIGHT - 1][game->lane] =
            game->walk ? WALK_RIGHT : WALK_LEFT;
    else if (game->state == WAITING)
        screen[HEIGHT - 1][game->lane] = WALK_LEFT;

    unsigned remaining = JOURNEY_STEPS - game->tick;
    if ((game->state == PLAYING || game->state == CLEARED) && remaining < HEIGHT)
        memset(screen[HEIGHT - 1 - remaining], FINISH_FLAG, WIDTH);
}

static int terminal_render(uint8_t screen[HEIGHT][WIDTH], const Game *game, bool tty)
{
    static const char *const states[] = { "Ready", "Playing", "Game over", "Cleared" };
    if (tty)
        fputs("\033[H", stdout);
    printf("%s  Tick %u  Lane %d  Lives %u  Blue %u%%\n",
           states[game->state], game->tick, game->lane + 1, game->lives, blue_duty(game));
    puts("+----+");
    const char symbols[] = { 'p', 'P', '#', 'F' };
    for (unsigned y = 0; y < HEIGHT; ++y) {
        putchar('|');
        for (unsigned x = 0; x < WIDTH; ++x)
            putchar(screen[y][x] == EMPTY ? ' ' : symbols[screen[y][x]]);
        puts("|");
    }
    puts("+----+");
    puts("Space/Enter: start or restart   a/d: move   q: quit");
    if (tty)
        fputs("\033[J", stdout);
    return fflush(stdout);
}

static void *lcd_thread(void *context)
{
    App *app = context;
    unsigned shown = 0;
    uint8_t screen[HEIGHT][WIDTH];
    for (;;) {
        pthread_mutex_lock(&app->mutex);
        while (shown == app->frame && !app->stop)
            pthread_cond_wait(&app->frame_ready, &app->mutex);
        if (app->stop) {
            pthread_mutex_unlock(&app->mutex);
            return NULL;
        }
        Game game = app->game;
        shown = app->frame;
        bool finish = app->finish;
        pthread_mutex_unlock(&app->mutex);

        compose(&game, screen);
        int result;
        if (app->hardware) {
            // 게임 상태 잠금을 해제한 뒤 별도의 I²C 잠금을 취한다.
            pthread_mutex_lock(&app->i2c);
            result = lcd_render(app->lcd, screen);
            int error = errno;
            pthread_mutex_unlock(&app->i2c);
            errno = error;
        } else {
            result = terminal_render(screen, &game, app->tty);
        }
        if (result < 0) {
            fail(app, "Display", errno);
            return NULL;
        }
        if (finish) {
            pthread_mutex_lock(&app->mutex);
            stop_locked(app);
            pthread_mutex_unlock(&app->mutex);
            return NULL;
        }
    }
}

static bool sound_stopped(App *app)
{
    return app ? stopping(app) : interrupted != 0;
}

static int tone(Gpio *gpio, App *app, unsigned hz, unsigned ms)
{
    if (!BUZZER_PWM || hz == 0) {
        if (gpio_buzzer(gpio, hz != 0) < 0)
            return -1;
        for (unsigned elapsed = 0; elapsed < ms && !sound_stopped(app); elapsed += 5)
            sleep_ms(5);
    } else {
        long half_ns = 500000000L / hz;
        unsigned cycles = hz * ms / 1000;
        for (unsigned i = 0; i < cycles && !sound_stopped(app); ++i) {
            for (int level = 1; level >= 0; --level) {
                if (gpio_buzzer(gpio, level != 0) < 0)
                    return -1;
                struct timespec delay = { .tv_nsec = half_ns };
                nanosleep(&delay, NULL);
            }
        }
    }
    return gpio_buzzer(gpio, false);
}

static int play(Gpio *gpio, App *app, int sound)
{
    static const unsigned notes[][5][2] = {
        { {660, 90}, {0, 30}, {880, 120} },
        { {190, 150}, {0, 60}, {0, 0} },
        { {440, 100}, {0, 40}, {260, 180} },
        { {523, 110}, {0, 35}, {659, 110}, {0, 35}, {880, 260} },
    };
    for (unsigned i = 0; i < sizeof notes[0] / sizeof notes[0][0] && !sound_stopped(app); ++i)
        if (notes[sound][i][1] && tone(gpio, app, notes[sound][i][0], notes[sound][i][1]) < 0)
            return -1;
    return 0;
}

static void *sound_thread(void *context)
{
    App *app = context;
    for (;;) {
        pthread_mutex_lock(&app->mutex);
        while (!app->sound_count && !app->stop)
            pthread_cond_wait(&app->sound_ready, &app->mutex);
        if (app->stop) {
            pthread_mutex_unlock(&app->mutex);
            return NULL;
        }
        int sound = app->sounds[app->sound_head];
        app->sound_head = (app->sound_head + 1) % (sizeof app->sounds / sizeof app->sounds[0]);
        --app->sound_count;
        pthread_mutex_unlock(&app->mutex);
        if (app->hardware && play(&app->gpio, app, sound) < 0) {
            fail(app, "Buzzer", errno);
            return NULL;
        }
    }
}

static void sleep_until_us(uint64_t deadline)
{
    struct timespec when = {
        .tv_sec = (time_t)(deadline / 1000000),
        .tv_nsec = (long)(deadline % 1000000) * 1000,
    };
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &when, NULL) == EINTR)
        continue;
}

static void *blue_pwm_thread(void *context)
{
    App *app = context;
    if (!app->hardware)
        return NULL;

    bool high = false;
    for (;;) {
        pthread_mutex_lock(&app->mutex);
        bool stop = app->stop;
        unsigned duty = blue_duty(&app->game);
        pthread_mutex_unlock(&app->mutex);
        if (stop)
            break;

        uint64_t start = monotonic_us();
        bool on = duty != 0;
        if (high != on && gpio_blue(&app->gpio, on) < 0)
            goto error;
        high = on;
        if (duty > 0 && duty < 100) {
            sleep_until_us(start + BLUE_PWM_PERIOD_US * duty / 100);
            if (gpio_blue(&app->gpio, false) < 0)
                goto error;
            high = false;
        }
        sleep_until_us(start + BLUE_PWM_PERIOD_US);
    }
    if (!high || gpio_blue(&app->gpio, false) == 0)
        return NULL;

error:
    fail(app, "Blue LED PWM", errno);
    return NULL;
}

static void terminal_key(App *app, bool *keyboard)
{
    struct pollfd input = { .fd = STDIN_FILENO, .events = POLLIN };
    if (poll(&input, 1, SENSOR_PERIOD_MS) <= 0)
        return;
    char key;
    if (!(input.revents & POLLIN) || read(STDIN_FILENO, &key, 1) != 1) {
        *keyboard = false;
        return;
    }
    pthread_mutex_lock(&app->mutex);
    if (key == 'q')
        stop_locked(app);
    if ((key == ' ' || key == '\n' || key == '\r') && app->game.state != PLAYING)
        app->start = true;
    unsigned capacity = sizeof app->keys / sizeof app->keys[0];
    if ((key == 'a' || key == 'd') && (app->game.state == PLAYING || app->start) &&
        app->key_count < capacity) {
        app->keys[(app->key_head + app->key_count) % capacity] = key == 'a' ? -1 : 1;
        ++app->key_count;
    }
    pthread_mutex_unlock(&app->mutex);
}

static void *gpio_thread(void *context)
{
    App *app = context;
    bool keyboard = !app->demo;
    int previous = 0;
    int stable = 0;
    unsigned count = 0;
    unsigned led_mask = 0;
    while (!stopping(app)) {
        if (!app->hardware) {
            if (keyboard)
                terminal_key(app, &keyboard);
            else
                sleep_ms(SENSOR_PERIOD_MS);
            continue;
        }

        int button = gpio_button(&app->gpio);
        if (button < 0) {
            fail(app, "Button", errno);
            return NULL;
        }
        if (button != previous)
            count = 0;
        previous = button;
        if (count < BUTTON_SAMPLES)
            ++count;

        pthread_mutex_lock(&app->mutex);
        if (count == BUTTON_SAMPLES && button != stable) {
            stable = button;
            if (stable && app->game.state != PLAYING)
                app->start = true;
        }
        unsigned next = (1u << app->game.lives) - 1;
        pthread_mutex_unlock(&app->mutex);
        if (next != led_mask && gpio_life_leds(&app->gpio, next) < 0) {
            fail(app, "LEDs", errno);
            return NULL;
        }
        led_mask = next;
        sleep_ms(SENSOR_PERIOD_MS);
    }
    return NULL;
}

static int open_lcd(Display *lcd, const char *side, unsigned address)
{
    if (lcd_open(lcd, I2C_DEVICE, address) == 0)
        return 0;
    int saved = errno;
    fprintf(stderr, "%s LCD on %s at 0x%02x: %s\n",
            side, I2C_DEVICE, address, strerror(saved));
    errno = saved;
    return -1;
}

static int address_check(unsigned right_address)
{
    const unsigned addresses[] = { LCD_LEFT_ADDR, right_address, ADXL345_ADDR };
    const char *const labels[] = { "Left LCD", "Right LCD", "ADXL345" };
    int first_error = 0;
    for (unsigned i = 0; i < 3; ++i) {
        int result = i < 2 ? lcd_probe(I2C_DEVICE, addresses[i]) :
                             adxl_probe(I2C_DEVICE, addresses[i]);
        int error = result < 0 ? errno : 0;
        printf("%-9s  0x%02x  %s\n", labels[i], addresses[i],
               error ? strerror(error) : "OK");
        if (!first_error)
            first_error = error;
    }
    errno = first_error;
    return first_error ? -1 : 0;
}

static int scan_lcd_addresses(void)
{
    const unsigned bases[] = { 0x20, 0x38 };
    bool found = false;
    for (unsigned i = 0; i < sizeof bases / sizeof bases[0] && !interrupted; ++i) {
        for (unsigned offset = 0; offset < 8 && !interrupted; ++offset) {
            unsigned address = bases[i] + offset;
            if (lcd_probe(I2C_DEVICE, address) == 0) {
                printf("0x%02x  responds\n", address);
                found = true;
            } else if (errno != EIO && errno != EREMOTEIO && errno != ENXIO) {
                return -1;
            }
        }
    }
    if (found || interrupted)
        return 0;
    fprintf(stderr, "No responses in LCD address ranges on %s\n", I2C_DEVICE);
    errno = ENXIO;
    return -1;
}

static int hardware_test(const char *device, unsigned right_address)
{
    if (strcmp(device, "i2c") == 0)
        return address_check(right_address);
    if (strcmp(device, "lcd-scan") == 0)
        return scan_lcd_addresses();

    if (strcmp(device, "lcd-left") == 0 || strcmp(device, "lcd-right") == 0) {
        bool right = strcmp(device, "lcd-right") == 0;
        Display lcd;
        if (open_lcd(&lcd, right ? "Right" : "Left", right ? right_address : LCD_LEFT_ADDR) < 0)
            return -1;
        int result = lcd_test(&lcd);
        close(lcd.fd);
        return result;
    }

    if (strcmp(device, "sensor") == 0) {
        int fd = adxl_open(I2C_DEVICE, ADXL345_ADDR);
        if (fd < 0)
            return -1;
        int result = 0;
        for (unsigned i = 0; i < 100 && !interrupted; ++i) {
            int sample;
            if (adxl_read_axis(fd, ADXL345_ADDR, SENSOR_AXIS, &sample) < 0) {
                result = -1;
                break;
            }
            printf("axis %d: %d\n", SENSOR_AXIS, sample * SENSOR_SIGN);
            sleep_ms(SENSOR_PERIOD_MS);
        }
        close(fd);
        return result;
    }

    bool leds = strcmp(device, "leds") == 0;
    bool button = strcmp(device, "button") == 0;
    bool buzzer = strcmp(device, "buzzer") == 0;
    if (!leds && !button && !buzzer) {
        errno = EINVAL;
        return -1;
    }
    Gpio gpio = {0};
    if (gpio_open(&gpio, leds, button, buzzer) < 0)
        return -1;
    int result = 0;
    if (leds) {
        for (unsigned color = 0; color < LIFE_LED_COUNT && !interrupted; ++color) {
            if ((result = gpio_life_leds(&gpio, 1u << color)) < 0)
                break;
            sleep_ms(500);
        }
        if (result == 0 && !interrupted && (result = gpio_life_leds(&gpio, 0)) == 0 &&
            (result = gpio_blue(&gpio, true)) == 0)
            sleep_ms(500);
    } else if (button) {
        int previous = -1;
        for (unsigned i = 0; i < 500 && !interrupted; ++i) {
            int value = gpio_button(&gpio);
            if (value < 0) {
                result = -1;
                break;
            }
            if (value != previous)
                puts(value ? "pressed" : "released");
            previous = value;
            sleep_ms(SENSOR_PERIOD_MS);
        }
    } else {
        for (int sound = SOUND_START; sound <= SOUND_CLEAR && !interrupted; ++sound)
            if ((result = play(&gpio, NULL, sound)) < 0)
                break;
    }
    int saved = errno;
    gpio_close(&gpio);
    errno = saved;
    return result;
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "--sim";
    bool sim = strcmp(mode, "--sim") == 0;
    bool demo = strcmp(mode, "--demo") == 0;
    bool hardware = strcmp(mode, "--hardware") == 0;
    bool test = strcmp(mode, "--test") == 0;
    unsigned right_address = LCD_RIGHT_ADDR;
    int option_index = test ? 3 : 2;
    bool right_option = hardware || (test && argc >= 3 &&
                        (strcmp(argv[2], "lcd-right") == 0 || strcmp(argv[2], "i2c") == 0));
    bool valid = (argc <= 2 && (sim || demo || hardware)) || (argc == 3 && test);
    if (right_option && argc == option_index + 2 &&
        strcmp(argv[option_index], "--right-lcd") == 0) {
        const char *value = argv[option_index + 1];
        char *end;
        unsigned long address = strtoul(value, &end, 0);
        valid = end != value && !*end && address >= 0x08 && address <= 0x77 &&
                address != LCD_LEFT_ADDR && address != ADXL345_ADDR;
        if (valid)
            right_address = (unsigned)address;
        else
            fprintf(stderr, "Invalid or conflicting right LCD address: %s\n", value);
    }
    if (!valid) {
        fprintf(stderr, "Usage: %s [--sim | --demo | --hardware [--right-lcd ADDRESS] | "
                        "--test {i2c|lcd-scan|lcd-left|lcd-right|sensor|leds|button|buzzer}]\n"
                        "The i2c and lcd-right tests also accept --right-lcd ADDRESS.\n", argv[0]);
        return EXIT_FAILURE;
    }

    struct sigaction signals = { .sa_handler = on_signal };
    sigemptyset(&signals.sa_mask);
    if (sigaction(SIGINT, &signals, NULL) < 0 || sigaction(SIGTERM, &signals, NULL) < 0) {
        perror("sigaction");
        return EXIT_FAILURE;
    }
    if (test) {
        if (hardware_test(argv[2], right_address) == 0)
            return EXIT_SUCCESS;
        perror(argv[2]);
        return EXIT_FAILURE;
    }

    App app = {
        .mutex = PTHREAD_MUTEX_INITIALIZER, .i2c = PTHREAD_MUTEX_INITIALIZER,
        .frame_ready = PTHREAD_COND_INITIALIZER, .sound_ready = PTHREAD_COND_INITIALIZER,
        .lcd = { { .fd = -1 }, { .fd = -1 } }, .sensor = -1,
        .hardware = hardware, .demo = demo, .calibrated = !hardware,
        .tty = sim && isatty(STDOUT_FILENO), .frame = 1,
    };
    struct termios saved;
    bool raw = false;
    bool hidden_cursor = false;
    int status = EXIT_FAILURE;
    unsigned started = 0;
    void *(*const workers[])(void *) = {
        sensor_thread, lcd_thread, sound_thread, gpio_thread, game_thread, blue_pwm_thread,
    };
    pthread_t threads[sizeof workers / sizeof workers[0]];

    if (hardware) {
        if (gpio_open(&app.gpio, true, true, true) < 0) {
            perror(errno == ENOSYS ? "GPIO (libgpiod 2 runtime required)" : GPIO_CHIP);
            goto cleanup;
        }
        app.sensor = adxl_open(I2C_DEVICE, ADXL345_ADDR);
        if (app.sensor < 0) {
            perror("ADXL345");
            goto cleanup;
        }
        if (open_lcd(&app.lcd[0], "Left", LCD_LEFT_ADDR) < 0 ||
            open_lcd(&app.lcd[1], "Right", right_address) < 0)
            goto cleanup;
    }
    if (sim && isatty(STDIN_FILENO)) {
        if (tcgetattr(STDIN_FILENO, &saved) < 0) {
            perror("tcgetattr");
            goto cleanup;
        }
        struct termios settings = saved;
        settings.c_lflag &= ~(ICANON | ECHO);
        settings.c_cc[VMIN] = 1;
        settings.c_cc[VTIME] = 0;
        if (tcsetattr(STDIN_FILENO, TCSANOW, &settings) < 0) {
            perror("tcsetattr");
            goto cleanup;
        }
        raw = true;
    }
    if (app.tty) {
        fputs("\033[2J\033[?25l", stdout);
        hidden_cursor = true;
    }

    sigset_t shutdown_signals;
    sigset_t previous_mask;
    sigemptyset(&shutdown_signals);
    sigaddset(&shutdown_signals, SIGINT);
    sigaddset(&shutdown_signals, SIGTERM);
    int error = pthread_sigmask(SIG_BLOCK, &shutdown_signals, &previous_mask);
    if (error) {
        fail(&app, "pthread_sigmask", error);
        goto cleanup;
    }
    // 작업 스레드는 종료 시그널을 차단하고 메인 스레드가 종료를 조정한다.
    for (; started < sizeof workers / sizeof workers[0]; ++started) {
        error = pthread_create(&threads[started], NULL, workers[started], &app);
        if (error) {
            fail(&app, "pthread_create", error);
            break;
        }
    }
    error = pthread_sigmask(SIG_SETMASK, &previous_mask, NULL);
    if (error) {
        fail(&app, "pthread_sigmask", error);
        goto cleanup;
    }
    while (!interrupted && !stopping(&app))
        sleep_ms(SENSOR_PERIOD_MS);
    status = EXIT_SUCCESS;

cleanup:
    pthread_mutex_lock(&app.mutex);
    stop_locked(&app);
    pthread_mutex_unlock(&app.mutex);
    for (unsigned i = 0; i < started; ++i)
        pthread_join(threads[i], NULL);
    if (raw)
        tcsetattr(STDIN_FILENO, TCSANOW, &saved);
    if (hidden_cursor) {
        fputs("\033[?25h", stdout);
        fflush(stdout);
    }
    for (unsigned i = 0; i < LCD_COUNT; ++i)
        if (app.lcd[i].fd >= 0)
            close(app.lcd[i].fd);
    if (app.sensor >= 0)
        close(app.sensor);
    gpio_close(&app.gpio);
    pthread_cond_destroy(&app.sound_ready);
    pthread_cond_destroy(&app.frame_ready);
    pthread_mutex_destroy(&app.i2c);
    pthread_mutex_destroy(&app.mutex);
    return app.failed ? EXIT_FAILURE : status;
}
