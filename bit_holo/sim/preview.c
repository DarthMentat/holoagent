#include <SDL.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "board_pins.h"
#include "bit_renderer.h"

#define WINDOW_SCALE 3
#define TARGET_FPS   60
#define FRAME_MS     (1000 / TARGET_FPS)

static const char *state_name(bit_state_t s)
{
    switch (s) {
    case BIT_STATE_YES:  return "YES";
    case BIT_STATE_NO:   return "NO";
    case BIT_STATE_IDLE:
    default:             return "IDLE";
    }
}

static void update_title(SDL_Window *win, bool auto_cycle, bool mirror_x)
{
    char title[128];
    snprintf(title, sizeof(title),
             "Bit Holo Preview (172x172 RGB565) | %s | auto:%s | mirror:%s",
             state_name(bit_renderer_get_state()),
             auto_cycle ? "ON" : "OFF",
             mirror_x ? "ON" : "OFF");
    SDL_SetWindowTitle(win, title);
}

int main(void)
{
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "SDL_Init error: %s\n", SDL_GetError());
        return 1;
    }

    SDL_Window *win = SDL_CreateWindow(
        "Bit Holo Preview",
        SDL_WINDOWPOS_CENTERED,
        SDL_WINDOWPOS_CENTERED,
        HOLO_SIZE * WINDOW_SCALE,
        HOLO_SIZE * WINDOW_SCALE,
        SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE
    );
    if (!win) {
        fprintf(stderr, "SDL_CreateWindow error: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }

    // Software renderer keeps GPU completely idle (cool & quiet)
    SDL_Renderer *ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    if (!ren) {
        fprintf(stderr, "SDL_CreateRenderer error: %s\n", SDL_GetError());
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 1;
    }
    SDL_RenderSetLogicalSize(ren, HOLO_SIZE, HOLO_SIZE);

    SDL_Texture *tex = SDL_CreateTexture(
        ren,
        SDL_PIXELFORMAT_RGB565,
        SDL_TEXTUREACCESS_STREAMING,
        HOLO_SIZE,
        HOLO_SIZE
    );
    if (!tex) {
        fprintf(stderr, "SDL_CreateTexture error: %s\n", SDL_GetError());
        SDL_DestroyRenderer(ren);
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 1;
    }

    uint16_t fb[HOLO_SIZE * HOLO_SIZE];
    bit_renderer_init();

    bool running = true;
    bool auto_cycle = true;
    bool mirror_x = false;
    uint32_t last_ticks = SDL_GetTicks();
    uint32_t last_cycle_ticks = last_ticks;

    update_title(win, auto_cycle, mirror_x);
    printf("Controls: [Space] cycle | [1] IDLE [2] YES [3] NO | [A] auto | [M] mirror | [Q/Esc] quit\n");

    while (running) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) {
                running = false;
            } else if (e.type == SDL_KEYDOWN && !e.key.repeat) {
                switch (e.key.keysym.sym) {
                case SDLK_q:
                case SDLK_ESCAPE:
                    running = false;
                    break;
                case SDLK_SPACE:
                    auto_cycle = false;
                    bit_renderer_set_state((bit_state_t)((bit_renderer_get_state() + 1) % BIT_STATE_COUNT));
                    update_title(win, auto_cycle, mirror_x);
                    break;
                case SDLK_1:
                    auto_cycle = false;
                    bit_renderer_set_state(BIT_STATE_IDLE);
                    update_title(win, auto_cycle, mirror_x);
                    break;
                case SDLK_2:
                    auto_cycle = false;
                    bit_renderer_set_state(BIT_STATE_YES);
                    update_title(win, auto_cycle, mirror_x);
                    break;
                case SDLK_3:
                    auto_cycle = false;
                    bit_renderer_set_state(BIT_STATE_NO);
                    update_title(win, auto_cycle, mirror_x);
                    break;
                case SDLK_a:
                    auto_cycle = !auto_cycle;
                    last_cycle_ticks = SDL_GetTicks();
                    update_title(win, auto_cycle, mirror_x);
                    break;
                case SDLK_m:
                    mirror_x = !mirror_x;
                    update_title(win, auto_cycle, mirror_x);
                    break;
                default:
                    break;
                }
            }
        }

        uint32_t now = SDL_GetTicks();
        uint32_t dt = now - last_ticks;
        if (dt == 0) {
            dt = 1;
        }
        last_ticks = now;

        if (auto_cycle && (now - last_cycle_ticks) >= 4000) {
            last_cycle_ticks = now;
            bit_renderer_set_state((bit_state_t)((bit_renderer_get_state() + 1) % BIT_STATE_COUNT));
            update_title(win, auto_cycle, mirror_x);
        }

        bit_renderer_render_frame(fb, dt);
        SDL_UpdateTexture(tex, NULL, fb, HOLO_SIZE * (int)sizeof(uint16_t));

        SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
        SDL_RenderClear(ren);
        SDL_RenderCopyEx(ren, tex, NULL, NULL, 0.0, NULL,
                         mirror_x ? SDL_FLIP_HORIZONTAL : SDL_FLIP_NONE);
        SDL_RenderPresent(ren);

        uint32_t elapsed = SDL_GetTicks() - now;
        if (elapsed < FRAME_MS) {
            SDL_Delay(FRAME_MS - elapsed);
        }
    }

    SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
