#include <SDL2/SDL.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SCREEN_W 960
#define SCREEN_H 540
#define CORRIDOR_LEN 100.0f
#define AUDIO_FREQ 22050

typedef enum {
    SFX_NONE = 0,
    SFX_CLICK,
    SFX_STEP,
    SFX_WIN,
    SFX_LOSE
} SfxType;

typedef enum {
    SCREEN_TITLE = 0,
    SCREEN_PLAYING,
    SCREEN_GAMEOVER
} GameScreen;

typedef struct {
    SDL_AudioDeviceID dev;
    SDL_atomic_t active_sfx;
    SDL_atomic_t muted;
    float phase;
    float step_cooldown;
    float breath_phase;
    float proximity;
    bool lamp_on;
    bool game_over;
} AudioEngine;

typedef struct {
    GameScreen screen;
    float pos;
    float battery;
    bool lamp_on;
    float enemy_pos;
    float enemy_dir;
    float detection;
    float audio_pulse;
    float end_timer;
    bool won;
    bool caught;
    bool out_of_battery;
    bool end_sfx_played;
} GameState;

typedef struct {
    bool active;
    SDL_FingerID id;
    int control; // 0: none, 1: back, 2: fwd
} TouchSlot;

static float clampf(float v, float lo, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void init_game(GameState *g, GameScreen start_screen) {
    g->screen = start_screen;
    g->pos = 0.0f;
    g->battery = 100.0f;
    g->lamp_on = true;
    g->enemy_pos = 58.0f;
    g->enemy_dir = -1.0f;
    g->detection = 0.0f;
    g->audio_pulse = 0.0f;
    g->end_timer = 0.0f;
    g->won = false;
    g->caught = false;
    g->out_of_battery = false;
    g->end_sfx_played = false;
}

static void audio_callback(void *userdata, Uint8 *stream, int len) {
    AudioEngine *a = (AudioEngine *)userdata;
    float *out = (float *)stream;
    int samples = len / (int)sizeof(float);

    int muted = SDL_AtomicGet(&a->muted);
    int sfx = SDL_AtomicGet(&a->active_sfx);
    float dt = 1.0f / (float)AUDIO_FREQ;

    for (int i = 0; i < samples; i++) {
        float s = 0.0f;

        if (!a->game_over && a->proximity > 0.05f) {
            a->breath_phase += dt * (2.2f + a->proximity * 4.5f);
            float env = powf(0.5f + 0.5f * sinf(a->breath_phase), 6.0f);
            s += sinf(a->phase * 145.0f) * env * 0.09f * a->proximity;
        }

        if (!a->game_over && a->lamp_on) {
            s += sinf(a->phase * 110.0f) * 0.015f;
        }

        if (sfx == SFX_CLICK) {
            s += sinf(a->phase * 920.0f) * expf(-a->step_cooldown * 45.0f) * 0.22f;
            a->step_cooldown += dt;
            if (a->step_cooldown > 0.08f) {
                SDL_AtomicSet(&a->active_sfx, SFX_NONE);
                a->step_cooldown = 0.0f;
                sfx = SFX_NONE;
            }
        } else if (sfx == SFX_STEP) {
            s += sinf(a->phase * 185.0f) * expf(-a->step_cooldown * 24.0f) * 0.20f;
            a->step_cooldown += dt;
            if (a->step_cooldown > 0.14f) {
                SDL_AtomicSet(&a->active_sfx, SFX_NONE);
                a->step_cooldown = 0.0f;
                sfx = SFX_NONE;
            }
        } else if (sfx == SFX_WIN) {
            float freq = (a->step_cooldown < 0.22f) ? 440.0f : 659.25f;
            s += sinf(a->phase * freq) * 0.20f;
            a->step_cooldown += dt;
            if (a->step_cooldown > 0.55f) {
                SDL_AtomicSet(&a->active_sfx, SFX_NONE);
                a->step_cooldown = 0.0f;
                sfx = SFX_NONE;
            }
        } else if (sfx == SFX_LOSE) {
            float freq = 190.0f - a->step_cooldown * 140.0f;
            if (freq < 60.0f) freq = 60.0f;
            s += sinf(a->phase * freq) * 0.26f;
            a->step_cooldown += dt;
            if (a->step_cooldown > 0.70f) {
                SDL_AtomicSet(&a->active_sfx, SFX_NONE);
                a->step_cooldown = 0.0f;
                sfx = SFX_NONE;
            }
        }

        a->phase += 2.0f * 3.14159265f * dt;
        if (a->phase > 100000.0f) a->phase -= 100000.0f;

        out[i] = muted ? 0.0f : clampf(s, -0.7f, 0.7f);
    }
}

static void trigger_sfx(AudioEngine *a, SfxType type) {
    if (a->dev == 0 || SDL_AtomicGet(&a->muted)) return;
    SDL_LockAudioDevice(a->dev);
    a->step_cooldown = 0.0f;
    SDL_AtomicSet(&a->active_sfx, (int)type);
    SDL_UnlockAudioDevice(a->dev);
}

static void draw_filled_rect(SDL_Renderer *r, int x, int y, int w, int h, Uint8 R, Uint8 G, Uint8 B, Uint8 A) {
    SDL_SetRenderDrawColor(r, R, G, B, A);
    SDL_Rect rect = { x, y, w, h };
    SDL_RenderFillRect(r, &rect);
}

static const uint8_t *glyph_5x7(char c) {
    static const uint8_t A[7] = {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11};
    static const uint8_t B[7] = {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E};
    static const uint8_t C[7] = {0x0F,0x10,0x10,0x10,0x10,0x10,0x0F};
    static const uint8_t D[7] = {0x1E,0x11,0x11,0x11,0x11,0x11,0x1E};
    static const uint8_t E[7] = {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F};
    static const uint8_t F[7] = {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10};
    static const uint8_t G[7] = {0x0F,0x10,0x10,0x17,0x11,0x11,0x0F};
    static const uint8_t H[7] = {0x11,0x11,0x11,0x1F,0x11,0x11,0x11};
    static const uint8_t I[7] = {0x1F,0x04,0x04,0x04,0x04,0x04,0x1F};
    static const uint8_t K[7] = {0x11,0x12,0x14,0x18,0x14,0x12,0x11};
    static const uint8_t L[7] = {0x10,0x10,0x10,0x10,0x10,0x10,0x1F};
    static const uint8_t M[7] = {0x11,0x1B,0x15,0x15,0x11,0x11,0x11};
    static const uint8_t N[7] = {0x11,0x19,0x15,0x13,0x11,0x11,0x11};
    static const uint8_t O[7] = {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E};
    static const uint8_t P[7] = {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10};
    static const uint8_t R[7] = {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11};
    static const uint8_t S[7] = {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E};
    static const uint8_t T[7] = {0x1F,0x04,0x04,0x04,0x04,0x04,0x04};
    static const uint8_t U[7] = {0x11,0x11,0x11,0x11,0x11,0x11,0x0E};
    static const uint8_t W[7] = {0x11,0x11,0x11,0x15,0x15,0x1B,0x11};
    static const uint8_t Y[7] = {0x11,0x11,0x0A,0x04,0x04,0x04,0x04};
    static const uint8_t SP[7] = {0x00,0x00,0x00,0x00,0x00,0x00,0x00};

    switch (c) {
        case 'A': return A; case 'B': return B; case 'C': return C; case 'D': return D;
        case 'E': return E; case 'F': return F; case 'G': return G; case 'H': return H;
        case 'I': return I; case 'K': return K; case 'L': return L; case 'M': return M;
        case 'N': return N; case 'O': return O; case 'P': return P; case 'R': return R;
        case 'S': return S; case 'T': return T; case 'U': return U; case 'W': return W;
        case 'Y': return Y; default: return SP;
    }
}

static void draw_text_5x7(SDL_Renderer *r, const char *text, int x, int y, int scale, Uint8 R, Uint8 G, Uint8 B) {
    int cx = x;
    for (size_t i = 0; text[i] != '\0'; i++) {
        const uint8_t *g = glyph_5x7(text[i]);
        for (int row = 0; row < 7; row++) {
            for (int col = 0; col < 5; col++) {
                if (g[row] & (1 << (4 - col))) {
                    draw_filled_rect(r, cx + col * scale, y + row * scale, scale, scale, R, G, B, 255);
                }
            }
        }
        cx += 6 * scale;
    }
}

static void render_mute_button(SDL_Renderer *r, bool muted) {
    draw_filled_rect(r, 410, 18, 140, 36, muted ? 178 : 54, muted ? 58 : 118, muted ? 78 : 186, 240);
    draw_text_5x7(r, muted ? "MUTED" : "SOUND", 434, 27, 3, 245, 248, 255);
}

static int control_at_point(int px, int py) {
    if (py >= SCREEN_H - 84) {
        if (px >= 24 && px <= 174) return 1;
        if (px >= 190 && px <= 340) return 2;
    }
    return 0;
}

static void sync_touch_movement(const TouchSlot *slots, int count, bool *move_back, bool *move_fwd) {
    bool back = false;
    bool fwd = false;
    for (int i = 0; i < count; i++) {
        if (!slots[i].active) continue;
        if (slots[i].control == 1) back = true;
        if (slots[i].control == 2) fwd = true;
    }
    *move_back = back;
    *move_fwd = fwd;
}

static void render_title_screen(SDL_Renderer *r, float time_s, bool muted) {
    for (int y = 0; y < SCREEN_H; y += 6) {
        float t = (float)y / (float)SCREEN_H;
        Uint8 bgR = (Uint8)(18 + 34 * fabsf(t - 0.5f));
        Uint8 bgG = (Uint8)(22 + 38 * (1.0f - t));
        Uint8 bgB = (Uint8)(52 + 64 * t);
        draw_filled_rect(r, 0, y, SCREEN_W, 6, bgR, bgG, bgB, 255);
    }

    float pulse = 0.82f + 0.18f * sinf(time_s * 3.2f);
    int beam_w = (int)(440.0f * pulse);
    draw_filled_rect(r, SCREEN_W / 2 - beam_w / 2, 65, beam_w, SCREEN_H - 130, 245, 178, 66, 52);

    draw_filled_rect(r, 170, 95, SCREEN_W - 340, 345, 22, 29, 52, 232);

    draw_text_5x7(r, "LAST BULB", 242, 138, 7, 252, 204, 96);
    draw_text_5x7(r, "DARK CORRIDOR SURVIVAL", 275, 214, 2, 136, 218, 198);

    draw_filled_rect(r, 345, 272, 270, 74, 42, 176, 132, 255);
    draw_text_5x7(r, "PLAY", 418, 291, 5, 14, 22, 34);

    draw_text_5x7(r, "TAP PLAY OR PRESS ENTER", 295, 372, 2, 185, 205, 235);
    draw_text_5x7(r, "TEAM DEMOPRO", 408, 468, 2, 150, 175, 215);

    render_mute_button(r, muted);
}

static void render_scene(SDL_Renderer *r, const GameState *g, float time_s, bool muted) {
    if (g->screen == SCREEN_TITLE) {
        render_title_screen(r, time_s, muted);
        return;
    }

    for (int y = 0; y < SCREEN_H; y += 6) {
        float t = (float)y / (float)SCREEN_H;
        Uint8 bgR = (Uint8)(16 + 32 * fabsf(t - 0.5f));
        Uint8 bgG = (Uint8)(20 + 36 * (1.0f - t));
        Uint8 bgB = (Uint8)(46 + 54 * t);
        draw_filled_rect(r, 0, y, SCREEN_W, 6, bgR, bgG, bgB, 255);
    }

    draw_filled_rect(r, 60, 70, SCREEN_W - 120, SCREEN_H - 170, 38, 30, 52, 255);
    draw_filled_rect(r, 60, SCREEN_H - 140, SCREEN_W - 120, 40, 62, 44, 58, 255);

    for (int i = 0; i < 14; i++) {
        float offset = fmodf(g->pos * 18.0f + i * 90.0f, (float)(SCREEN_W - 120));
        int x = 60 + (int)offset;
        draw_filled_rect(r, x, SCREEN_H - 140, 6, 40, 102, 74, 86, 255);
    }

    float exit_ratio = clampf(g->pos / CORRIDOR_LEN, 0.0f, 1.0f);
    int door_w = 24 + (int)(exit_ratio * 90.0f);
    int door_h = 60 + (int)(exit_ratio * 180.0f);
    int door_x = SCREEN_W / 2 - door_w / 2;
    int door_y = (SCREEN_H - 100) - door_h;
    draw_filled_rect(r, door_x, door_y, door_w, door_h, 24, 170, 132, 255);

    float flicker = (g->battery < 25.0f) ? (0.55f + 0.45f * sinf(time_s * 29.0f)) : 1.0f;
    if (g->lamp_on && g->battery > 0.0f) {
        int beam_w = (int)(320.0f * (g->battery / 100.0f) * flicker) + 90;
        int beam_x = SCREEN_W / 2 - beam_w / 2;
        draw_filled_rect(r, beam_x, 95, beam_w, SCREEN_H - 210, 245, 178, 66, 68);
    }

    float dist = fabsf(g->enemy_pos - g->pos);
    if (dist < 28.0f) {
        float intensity = 1.0f - (dist / 28.0f);
        Uint8 a = (Uint8)(clampf(intensity * 135.0f * (0.5f + 0.5f * sinf(g->audio_pulse)), 0.0f, 165.0f));
        draw_filled_rect(r, 0, 0, SCREEN_W, 18, 225, 58, 78, a);
        draw_filled_rect(r, 0, SCREEN_H - 18, SCREEN_W, 18, 225, 58, 78, a);
    }

    draw_filled_rect(r, 24, 24, 220, 20, 28, 32, 46, 255);
    int bat_w = (int)(216.0f * clampf(g->battery / 100.0f, 0.0f, 1.0f));
    draw_filled_rect(r, 26, 26, bat_w, 16, g->battery > 35.0f ? 80 : 240, g->battery > 35.0f ? 210 : 120, 95, 255);

    draw_filled_rect(r, SCREEN_W - 244, 24, 220, 20, 28, 32, 46, 255);
    int det_w = (int)(216.0f * clampf(g->detection / 100.0f, 0.0f, 1.0f));
    draw_filled_rect(r, SCREEN_W - 242, 26, det_w, 16, 235, 64, 92, 255);

    render_mute_button(r, muted);

    draw_filled_rect(r, 24, SCREEN_H - 76, 150, 56, 52, 126, 184, 235);
    draw_text_5x7(r, "BACK", 63, SCREEN_H - 58, 3, 245, 248, 255);

    draw_filled_rect(r, 190, SCREEN_H - 76, 150, 56, 46, 179, 130, 235);
    draw_text_5x7(r, "FWD", 238, SCREEN_H - 58, 3, 14, 22, 34);

    draw_filled_rect(r, SCREEN_W - 210, SCREEN_H - 76, 186, 56,
                     g->lamp_on ? 214 : 110, g->lamp_on ? 137 : 76, 56, 240);
    draw_text_5x7(r, "LAMP", SCREEN_W - 153, SCREEN_H - 58, 3, 14, 22, 34);

    if (g->screen == SCREEN_GAMEOVER) {
        draw_filled_rect(r, 0, 0, SCREEN_W, SCREEN_H, 10, 14, 28, 215);
        draw_filled_rect(r, 150, 105, SCREEN_W - 300, SCREEN_H - 205, 26, 34, 58, 245);

        const char *title = g->won ? "ESCAPED" : (g->caught ? "CAUGHT" : "NO BATTERY");
        Uint8 tR = g->won ? 72 : 240;
        Uint8 tG = g->won ? 225 : 92;
        Uint8 tB = g->won ? 160 : 112;

        draw_text_5x7(r, title, 250, 142, 6, tR, tG, tB);
        draw_text_5x7(r, "BATTERY", 220, 224, 3, 245, 195, 95);
        draw_filled_rect(r, 410, 221, (int)(260.0f * clampf(g->battery / 100.0f, 0.0f, 1.0f)), 24, 95, 220, 140, 255);

        draw_text_5x7(r, "DETECTION", 220, 264, 3, 235, 110, 130);
        draw_filled_rect(r, 410, 261, (int)(260.0f * clampf(g->detection / 100.0f, 0.0f, 1.0f)), 24, 235, 78, 102, 255);

        if (g->end_timer >= 0.8f) {
            draw_filled_rect(r, 230, 315, 235, 52, 46, 179, 130, 255);
            draw_text_5x7(r, "RETRY", 296, 329, 4, 14, 22, 34);

            draw_filled_rect(r, 495, 315, 235, 52, 52, 126, 184, 255);
            draw_text_5x7(r, "TITLE", 560, 329, 4, 245, 248, 255);
        }
        draw_text_5x7(r, "TEAM DEMOPRO", 408, 400, 2, 140, 165, 205);
        render_mute_button(r, muted);
    }
}

int main(int argc, char *argv[]) {
    (void)argc; (void)argv;

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) != 0) {
        fprintf(stderr, "SDL_Init error: %s\n", SDL_GetError());
        return 1;
    }

    SDL_Window *win = SDL_CreateWindow(
        "Last Bulb - المصباح الأخير",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        SCREEN_W, SCREEN_H, SDL_WINDOW_SHOWN | SDL_WINDOW_ALLOW_HIGHDPI | SDL_WINDOW_RESIZABLE
    );
    SDL_Renderer *ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    SDL_RenderSetLogicalSize(ren, SCREEN_W, SCREEN_H);
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);

    AudioEngine audio = {0};
    SDL_AtomicSet(&audio.muted, 0);

    SDL_AudioSpec want = {0}, have = {0};
    want.freq = AUDIO_FREQ;
    want.format = AUDIO_F32SYS;
    want.channels = 1;
    want.samples = 1024;
    want.callback = audio_callback;
    want.userdata = &audio;

    audio.dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (audio.dev != 0) {
        SDL_PauseAudioDevice(audio.dev, 0);
    }

    GameState g;
    init_game(&g, SCREEN_TITLE);

    TouchSlot touches[8] = {0};
    bool mouse_down = false;
    int mouse_control = 0;
    bool key_fwd = false;
    bool key_back = false;
    bool move_fwd = false;
    bool move_back = false;
    float step_sound_timer = 0.0f;
    bool running = true;
    Uint32 last_ticks = SDL_GetTicks();

    while (running) {
        Uint32 now = SDL_GetTicks();
        float dt = (now - last_ticks) / 1000.0f;
        if (dt > 0.05f) dt = 0.05f;
        last_ticks = now;
        float time_s = now / 1000.0f;

        bool muted = (SDL_AtomicGet(&audio.muted) != 0);

        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) running = false;

            if (e.type == SDL_KEYDOWN) {
                if (e.key.keysym.sym == SDLK_m) {
                    int next_muted = muted ? 0 : 1;
                    SDL_AtomicSet(&audio.muted, next_muted);
                    if (next_muted) SDL_AtomicSet(&audio.active_sfx, SFX_NONE);
                    muted = (next_muted != 0);
                } else if (g.screen == SCREEN_TITLE) {
                    if (e.key.keysym.sym == SDLK_RETURN || e.key.keysym.sym == SDLK_SPACE) {
                        init_game(&g, SCREEN_PLAYING);
                        trigger_sfx(&audio, SFX_CLICK);
                    }
                } else if (g.screen == SCREEN_GAMEOVER) {
                    if (e.key.keysym.sym == SDLK_ESCAPE) {
                        init_game(&g, SCREEN_TITLE);
                        key_fwd = key_back = false;
                    } else if (e.key.keysym.sym == SDLK_r && g.end_timer >= 0.8f) {
                        init_game(&g, SCREEN_PLAYING);
                        trigger_sfx(&audio, SFX_CLICK);
                    }
                } else {
                    if (e.key.keysym.sym == SDLK_ESCAPE) {
                        init_game(&g, SCREEN_TITLE);
                        key_fwd = key_back = false;
                    } else if (e.key.keysym.sym == SDLK_r) {
                        init_game(&g, SCREEN_PLAYING);
                        trigger_sfx(&audio, SFX_CLICK);
                    } else {
                        if (e.key.keysym.sym == SDLK_RIGHT || e.key.keysym.sym == SDLK_w) key_fwd = true;
                        if (e.key.keysym.sym == SDLK_LEFT  || e.key.keysym.sym == SDLK_s) key_back = true;
                        if (e.key.keysym.sym == SDLK_SPACE || e.key.keysym.sym == SDLK_f) {
                            g.lamp_on = !g.lamp_on;
                            trigger_sfx(&audio, SFX_CLICK);
                        }
                    }
                }
            }
            if (e.type == SDL_KEYUP) {
                if (e.key.keysym.sym == SDLK_RIGHT || e.key.keysym.sym == SDLK_w) key_fwd = false;
                if (e.key.keysym.sym == SDLK_LEFT  || e.key.keysym.sym == SDLK_s) key_back = false;
            }

            if (e.type == SDL_FINGERDOWN) {
                int px = (int)(e.tfinger.x * SCREEN_W);
                int py = (int)(e.tfinger.y * SCREEN_H);

                if (px >= 410 && px <= 550 && py >= 18 && py <= 54) {
                    int next_muted = muted ? 0 : 1;
                    SDL_AtomicSet(&audio.muted, next_muted);
                    if (next_muted) SDL_AtomicSet(&audio.active_sfx, SFX_NONE);
                    muted = (next_muted != 0);
                    continue;
                }

                if (g.screen == SCREEN_TITLE) {
                    if (px >= 345 && px <= 615 && py >= 272 && py <= 346) {
                        init_game(&g, SCREEN_PLAYING);
                        trigger_sfx(&audio, SFX_CLICK);
                    }
                } else if (g.screen == SCREEN_GAMEOVER) {
                    if (g.end_timer >= 0.8f) {
                        if (px >= 230 && px <= 465 && py >= 315 && py <= 367) {
                            init_game(&g, SCREEN_PLAYING);
                            trigger_sfx(&audio, SFX_CLICK);
                        } else if (px >= 495 && px <= 730 && py >= 315 && py <= 367) {
                            init_game(&g, SCREEN_TITLE);
                        }
                    }
                } else {
                    if (py >= SCREEN_H - 84 && px >= SCREEN_W - 210 && px <= SCREEN_W - 24) {
                        g.lamp_on = !g.lamp_on;
                        trigger_sfx(&audio, SFX_CLICK);
                    } else {
                        for (int i = 0; i < 8; i++) {
                            if (!touches[i].active) {
                                touches[i].active = true;
                                touches[i].id = e.tfinger.fingerId;
                                touches[i].control = control_at_point(px, py);
                                break;
                            }
                        }
                    }
                }
            } else if (e.type == SDL_FINGERMOTION) {
                int px = (int)(e.tfinger.x * SCREEN_W);
                int py = (int)(e.tfinger.y * SCREEN_H);
                for (int i = 0; i < 8; i++) {
                    if (touches[i].active && touches[i].id == e.tfinger.fingerId) {
                        touches[i].control = (g.screen == SCREEN_PLAYING) ? control_at_point(px, py) : 0;
                        break;
                    }
                }
            } else if (e.type == SDL_FINGERUP) {
                for (int i = 0; i < 8; i++) {
                    if (touches[i].active && touches[i].id == e.tfinger.fingerId) {
                        touches[i].active = false;
                        touches[i].control = 0;
                        break;
                    }
                }
            } else if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == SDL_BUTTON_LEFT) {
                int px = e.button.x;
                int py = e.button.y;

                if (px >= 410 && px <= 550 && py >= 18 && py <= 54) {
                    int next_muted = muted ? 0 : 1;
                    SDL_AtomicSet(&audio.muted, next_muted);
                    if (next_muted) SDL_AtomicSet(&audio.active_sfx, SFX_NONE);
                    muted = (next_muted != 0);
                    continue;
                }

                if (g.screen == SCREEN_TITLE) {
                    if (px >= 345 && px <= 615 && py >= 272 && py <= 346) {
                        init_game(&g, SCREEN_PLAYING);
                        trigger_sfx(&audio, SFX_CLICK);
                    }
                } else if (g.screen == SCREEN_GAMEOVER) {
                    if (g.end_timer >= 0.8f) {
                        if (px >= 230 && px <= 465 && py >= 315 && py <= 367) {
                            init_game(&g, SCREEN_PLAYING);
                            trigger_sfx(&audio, SFX_CLICK);
                        } else if (px >= 495 && px <= 730 && py >= 315 && py <= 367) {
                            init_game(&g, SCREEN_TITLE);
                        }
                    }
                } else {
                    if (py >= SCREEN_H - 84 && px >= SCREEN_W - 210 && px <= SCREEN_W - 24) {
                        g.lamp_on = !g.lamp_on;
                        trigger_sfx(&audio, SFX_CLICK);
                    } else {
                        mouse_down = true;
                        mouse_control = control_at_point(px, py);
                    }
                }
            } else if (e.type == SDL_MOUSEMOTION && mouse_down) {
                mouse_control = (g.screen == SCREEN_PLAYING) ? control_at_point(e.motion.x, e.motion.y) : 0;
            } else if (e.type == SDL_MOUSEBUTTONUP && e.button.button == SDL_BUTTON_LEFT) {
                mouse_down = false;
                mouse_control = 0;
            }
        }

        bool touch_back = false, touch_fwd = false;
        sync_touch_movement(touches, 8, &touch_back, &touch_fwd);
        move_back = key_back || touch_back || (mouse_down && mouse_control == 1);
        move_fwd  = key_fwd  || touch_fwd  || (mouse_down && mouse_control == 2);

        if (g.screen == SCREEN_PLAYING) {
            if (move_fwd) g.pos = clampf(g.pos + 9.5f * dt, 0.0f, CORRIDOR_LEN);
            if (move_back) g.pos = clampf(g.pos - 7.0f * dt, 0.0f, CORRIDOR_LEN);

            if (g.lamp_on) {
                g.battery = clampf(g.battery - 4.2f * dt, 0.0f, 100.0f);
                if (g.battery <= 0.0f) {
                    g.lamp_on = false;
                    g.out_of_battery = true;
                }
            }

            g.enemy_pos += g.enemy_dir * 8.0f * dt;
            if (g.enemy_pos > 88.0f) { g.enemy_pos = 88.0f; g.enemy_dir = -1.0f; }
            if (g.enemy_pos < 22.0f) { g.enemy_pos = 22.0f; g.enemy_dir = 1.0f; }

            float dist = fabsf(g.enemy_pos - g.pos);
            float threat = 0.0f;
            if (dist < 22.0f && g.lamp_on) threat += 26.0f;
            if ((move_fwd || move_back) && dist < 16.0f) threat += 14.0f;

            if (threat > 0.0f) g.detection = clampf(g.detection + threat * dt, 0.0f, 100.0f);
            else g.detection = clampf(g.detection - 18.0f * dt, 0.0f, 100.0f);

            g.audio_pulse += dt * (dist < 25.0f ? 14.0f : 5.0f);

            step_sound_timer += dt;
            if ((move_fwd || move_back || dist < 24.0f) && step_sound_timer >= 0.45f) {
                step_sound_timer = 0.0f;
                trigger_sfx(&audio, SFX_STEP);
            }

            if (g.detection >= 100.0f) g.caught = true;
            if (g.pos >= CORRIDOR_LEN) g.won = true;

            if (g.won || g.caught || g.out_of_battery) {
                g.screen = SCREEN_GAMEOVER;
                g.end_timer = 0.0f;
                g.end_sfx_played = false;
                memset(touches, 0, sizeof(touches));
                mouse_down = false;
                mouse_control = 0;
            } else if (audio.dev != 0) {
                SDL_LockAudioDevice(audio.dev);
                audio.proximity = clampf(1.0f - (dist / 28.0f), 0.0f, 1.0f);
                audio.lamp_on = g.lamp_on;
                audio.game_over = false;
                SDL_UnlockAudioDevice(audio.dev);
            }
        } else if (g.screen == SCREEN_GAMEOVER) {
            g.end_timer += dt;
            if (!g.end_sfx_played) {
                g.end_sfx_played = true;
                trigger_sfx(&audio, g.won ? SFX_WIN : SFX_LOSE);
            }
            if (audio.dev != 0) {
                SDL_LockAudioDevice(audio.dev);
                audio.proximity = 0.0f;
                audio.lamp_on = false;
                audio.game_over = true;
                SDL_UnlockAudioDevice(audio.dev);
            }
        } else {
            if (audio.dev != 0) {
                SDL_LockAudioDevice(audio.dev);
                audio.proximity = 0.0f;
                audio.lamp_on = false;
                audio.game_over = true;
                SDL_UnlockAudioDevice(audio.dev);
            }
        }

        render_scene(ren, &g, time_s, muted);
        SDL_RenderPresent(ren);
    }

    if (audio.dev != 0) {
        SDL_PauseAudioDevice(audio.dev, 1);
        SDL_CloseAudioDevice(audio.dev);
    }
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
