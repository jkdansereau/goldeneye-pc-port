#include <math.h>
#include <string.h>
#include <SDL.h>
#include <ultra64.h>

#include "bondtypes.h"
#include "chrai.h"
#include "config.h"
#include "front.h"
#include "lv.h"
#include "math_atan2f.h"
#include "mp_weapon.h"
#include "mpbots.h"
#include "mpstages.h"
#include "player.h"
#include "platform.h"
#include "rommod.h"
#include "stan.h"
#include "system.h"
#ifdef GE_ONLINE
#include "net/netplay.h"
#endif

#define BOT_DEG (180.0f / 3.14159265f)
#define BOT_BLOCKERS (CDTYPE_OBJS | CDTYPE_DOORS | CDTYPE_PATHBLOCKER | CDTYPE_AIOPAQUE)

extern MENU current_menu;
extern float fabsf(float);
extern void init_mp_options_for_scenario(s32 numplayers);
extern s32 g_stopPlayFlag, g_gameOverFlag;
extern s32 num_chars_selectable_mp;

struct Bot {
    coord3d last;
    float heading;
    unsigned tick;
};

static struct Bot bots[4];
static SDL_atomic_t requested, active, setupPads;
static SDL_atomic_t pads[4];
static int stage, entered, quickMatch, cfgBots;
static unsigned charSelectTick;
static _Thread_local int audioMatch;
static unsigned computePad(int seat, signed char *x, signed char *y);

static s32 *const settings[] = {
    &selected_num_players, &selected_folder_num, &MP_stage_selected,
    &scenario, &game_length, &unlock_stage_select, &unlock_game_length,
    &unlock_chars, &unlock_weapon_select, &unlock_handicap,
    &unlock_control_style, &unlock_aim_sight,
    &player_char[0], &player_char[1], &player_char[2], &player_char[3],
    &player_handicap[0], &player_handicap[1], &player_handicap[2], &player_handicap[3],
    &controlstyle_player[0], &controlstyle_player[1], &controlstyle_player[2], &controlstyle_player[3]
};
static s32 savedSettings[sizeof(settings) / sizeof(settings[0])];
static s32 savedWeaponSet;

PD_CONSTRUCTOR static void mpBotsConfigInit(void)
{
    configRegisterInt("Game.MpBots", &cfgBots, 0, 1);
}

void mpBotsRequest(void)
{
    SDL_AtomicSet(&requested, 1);
}

int mpBotsActive(void)
{
    return SDL_AtomicGet(&active);
}

int mpBotsPadsEnabled(void)
{
    return mpBotsActive() || SDL_AtomicGet(&setupPads);
}

int mpBotsMuteSfx(void)
{
    return audioMatch && get_cur_playernum() != 0;
}

static int setupAllowed(void)
{
    return !rommodActiveName()[0]
#ifdef GE_ONLINE
        && !netplayActive()
#endif
        ;
}

static int inMpSetup(void)
{
    return current_menu >= MENU_MP_OPTIONS && current_menu <= MENU_MP_TEAMS;
}

static void beginMatch(int level, int quick)
{
    memset(bots, 0, sizeof(bots));
    for (int seat = 1; seat < 4; ++seat)
        SDL_AtomicSet(&pads[seat], 0);
    stage = level;
    entered = 0;
    quickMatch = quick;
    SDL_AtomicSet(&active, 1);
    sysLogPrintf(LOG_INFO, "mpbots: starting stage %d with 1 human + %d bots (scenario %d, weapons %d)",
        stage, selected_num_players - 1, scenario, getMPWeaponSet());
}

static int characterTaken(int character)
{
    for (int seat = 0; seat < selected_num_players; ++seat) {
        if (player_has_selected_char[seat] && player_char[seat] == character)
            return 1;
    }
    return 0;
}

static void setupCharacterPads(void)
{
    if (current_menu != MENU_MP_CHAR_SELECT || !player_has_selected_char[0]) {
        for (int seat = 1; seat < 4; ++seat)
            SDL_AtomicSet(&pads[seat], 0);
        charSelectTick = 0;
        return;
    }
    int seat = 1;
    while (seat < selected_num_players && player_has_selected_char[seat])
        ++seat;

    // Hold each menu press long enough for SI to sample it, then release.
    unsigned button = 0;
    if (++charSelectTick % 8 < 4 && seat < selected_num_players) {
        int character = mp_char_cur_select_player[seat];
        button = A_BUTTON;
        if (characterTaken(character)) {
            int next = character + 1;
            while (next < num_chars_selectable_mp && characterTaken(next))
                ++next;
            button = next < num_chars_selectable_mp ? R_CBUTTONS : L_CBUTTONS;
        }
    }
    for (int i = 1; i < 4; ++i)
        SDL_AtomicSet(&pads[i], i == seat ? button : 0);
}

static void defaultRoster(void)
{
    if (MP_stage_selected < MP_STAGE_RANDOM || MP_stage_selected >= mpStagesCount())
        MP_stage_selected = MP_STAGE_TEMPLE;
    init_mp_options_for_scenario(4);
}

void mpBotsGameTick(void)
{
    if (!mpBotsPadsEnabled() && !cfgBots && !SDL_AtomicGet(&requested))
        return;
    int current = lvlGetCurrentStageToLoad();
    if (mpBotsActive()) {
        if (current == stage) {
            entered = 1;
            audioMatch = 1;
            /* Publish each pad in one operation for the scheduler's SI poll. */
            for (int seat = 1; seat < getPlayerCount(); ++seat) {
                signed char x, y;
                unsigned buttons = computePad(seat, &x, &y);
                SDL_AtomicSet(&pads[seat], buttons | ((u32)(u8)x << 16) | ((u32)(u8)y << 24));
            }
        } else if (entered || current != LEVELID_TITLE) {
            audioMatch = 0;
            SDL_AtomicSet(&active, 0);
            if (quickMatch) {
                for (unsigned i = 0; i < sizeof(settings) / sizeof(settings[0]); ++i)
                    *settings[i] = savedSettings[i];
                setMPWeaponSet(savedWeaponSet);
                sysLogPrintf(LOG_INFO, "mpbots: local multiplayer settings restored");
            }
        }
        if (mpBotsActive())
            return;
    }

    int previousSetup = SDL_AtomicGet(&setupPads);
    int eligible = cfgBots && current == LEVELID_TITLE && setupAllowed();
    int setup = eligible && (current_menu == MENU_MODE_SELECT || inMpSetup());
    if (previousSetup && eligible && gamemode == GAMEMODE_MULTI &&
        menu_update == MENU_RUN_STAGE && selected_num_players >= 2 && selected_num_players <= 4) {
        beginMatch(selected_stage, 0);
        SDL_AtomicSet(&setupPads, 0);
        return;
    }
    SDL_AtomicSet(&setupPads, setup);
    if (setup) {
        if ((current_menu == MENU_MODE_SELECT && maybe_prev_menu == MENU_MP_OPTIONS) ||
            (!previousSetup && inMpSetup()))
            defaultRoster();
        setupCharacterPads();
    } else if (previousSetup && current == LEVELID_TITLE && inMpSetup()) {
        frontChangeMenu(MENU_MODE_SELECT, FALSE);
    }

    if (current == LEVELID_TITLE && setupAllowed() &&
        (current_menu == MENU_FILE_SELECT || current_menu == MENU_MODE_SELECT || inMpSetup()) &&
        SDL_AtomicSet(&requested, 0)) {
        struct mp_stage_setup *maps = mpStagesTable();
        int map = current_menu >= MENU_MP_OPTIONS ? MP_stage_selected : MP_STAGE_TEMPLE;
        if (map <= MP_STAGE_RANDOM || map >= mpStagesCount() || maps[map].max_player < 4)
            map = MP_STAGE_TEMPLE;

        for (unsigned i = 0; i < sizeof(settings) / sizeof(settings[0]); ++i)
            savedSettings[i] = *settings[i];
        savedWeaponSet = getMPWeaponSet();
        gamemode = GAMEMODE_MULTI;
        selected_folder_num = -1;
        reset_mp_options_for_scenario(SCENARIO_NORMAL);
        if (current_menu < MENU_MP_OPTIONS)
            setMPWeaponSet(1); /* Pistols for a quick match; keep the MP setup's choice. */
        /* The stock initializer indexes the vanilla stage table. */
        MP_stage_selected = MP_STAGE_TEMPLE;
        init_mp_options_for_scenario(4);
        MP_stage_selected = map;
        selected_stage = maps[map].stage_id;
        briefingpage = -1;
        beginMatch(selected_stage, 1);
        SDL_AtomicSet(&setupPads, 0);
        frontChangeMenu(MENU_RUN_STAGE, TRUE);
    }
}

static float distance2(const coord3d *a, const coord3d *b)
{
    float x = b->x - a->x, z = b->z - a->z;
    return x*x + z*z;
}

static float turnError(float goal, float current)
{
    float delta = goal - current;
    while (delta > 180.0f) delta -= 360.0f;
    while (delta < -180.0f) delta += 360.0f;
    return delta;
}

static int clearPath(const PropRecord *from, float x, float y, float z, StandTile *destination, int blockers)
{
    StandTile *tile = from->stan;
    return tile && stanTestLineUnobstructed(&tile, from->pos.x, from->pos.z,
        x, z, blockers, from->pos.y, from->pos.y, y, y) &&
        (!destination || tile == destination);
}

static int clearAhead(const PropRecord *prop, float angle, int blockers)
{
    float rad = angle / BOT_DEG;
    return clearPath(prop, prop->pos.x - 100.0f * sinf(rad), prop->pos.y,
        prop->pos.z + 100.0f * cosf(rad), NULL, blockers);
}

static signed char botStick(float error, float velocity)
{
    float steer = error - velocity * 3.5f;
    float magnitude = fabsf(steer);
    if (magnitude < 0.6f) return 0;
    if (magnitude > 22.0f) magnitude = 22.0f;
    return (signed char)((steer < 0 ? -1 : 1) * (12.0f + magnitude * 3.3f));
}

static float explore(PropRecord *prop, float heading, int right)
{
    static const int offsets[] = { 0, 30, -30, 60, -60, 90, -90, 135, -135, 180 };
    for (unsigned i = 0; i < sizeof(offsets) / sizeof(offsets[0]); ++i) {
        float angle = heading + offsets[i] * right;
        if (clearAhead(prop, angle, BOT_BLOCKERS & ~CDTYPE_DOORS))
            return angle;
    }
    return heading + 150.0f * right;
}

static unsigned computePad(int seat, signed char *x, signed char *y)
{
    struct Bot *bot = &bots[seat];
    struct player *p = g_playerPointers[seat];
    PropRecord *target = NULL, *pickup = NULL;
    unsigned buttons = 0;
    float nearest = 1500.0f * 1500.0f, pickupDist = 1500.0f * 1500.0f;
    float yaw, pitch = 0.0f, range = 0.0f;
    int armed;
    *x = *y = 0;
    if (!entered || current_menu != MENU_RUN_STAGE || !p)
        return 0;
    if (g_gameOverFlag == 1 && p->mpmenumode != MENU_FINISHED)
        return (++bot->tick % 12 < 6) ? START_BUTTON : 0;
    if (g_stopPlayFlag || g_gameOverFlag || !p->prop || !p->prop->stan)
        return 0;

    ++bot->tick;
    if (p->bonddead)
        return (bot->tick % 12 < 6) ? Z_TRIG : 0;

    p->cur_player_control_type_0 = CONTROLLER_CONFIG_SOLITARE;
    armed = p->hands[GUNRIGHT].weaponnum > ITEM_FIST;
    if (bot->tick % 30 == 1) {
        int stuck = bot->tick > 30 && distance2(&p->prop->pos, &bot->last) < 225.0f;
        bot->last = p->prop->pos;
        bot->heading = explore(p->prop, p->vv_theta + (stuck ? 90.0f : 0.0f),
            ((bot->tick / 30 + seat) & 1) ? 1 : -1);
    }

    for (int i = 0; i < getPlayerCount(); ++i) {
        struct player *rival = g_playerPointers[i];
        if (i == seat || !rival || rival->bonddead || !rival->prop || !rival->prop->stan)
            continue;
        if ((scenario == SCENARIO_2v2 || scenario == SCENARIO_3v1 || scenario == SCENARIO_2v1) &&
            g_playerPlayerData[i].have_token_or_goldengun ==
            g_playerPlayerData[seat].have_token_or_goldengun)
            continue;
        PropRecord *prop = rival->prop;
        float dist = distance2(&p->prop->pos, &prop->pos);
        if (dist < nearest && clearPath(p->prop, prop->pos.x, prop->pos.y, prop->pos.z,
                prop->stan, BOT_BLOCKERS)) {
            target = prop;
            nearest = dist;
        }
    }

    if (!armed || p->hands[GUNRIGHT].weapon_ammo_in_magazine == 0) {
        for (PropRecord *prop = g_ActivePropsHead; prop; prop = prop->next) {
            if (prop->type != PROP_TYPE_WEAPON || prop->parent || !prop->stan ||
                prop->timetoregen || !(prop->flags & PROPFLAG_ENABLED))
                continue;
            float dist = distance2(&p->prop->pos, &prop->pos);
            if (dist < pickupDist && clearPath(p->prop, prop->pos.x, p->prop->pos.y, prop->pos.z,
                    prop->stan, BOT_BLOCKERS)) {
                pickup = prop;
                pickupDist = dist;
            }
        }
    }

    PropRecord *goal = pickup ? pickup : target;
    yaw = bot->heading;
    if (goal) {
        float dx = goal->pos.x - p->prop->pos.x, dz = goal->pos.z - p->prop->pos.z;
        range = sqrtf(dx*dx + dz*dz);
        yaw = atan2f(-dx, dz) * BOT_DEG;
        if (goal == target)
            pitch = atan2f(goal->pos.y - p->prop->pos.y - 12.0f, range) * BOT_DEG;
    }
    float angle = turnError(yaw, p->vv_theta), elevation = turnError(pitch, p->vv_verta);
    *x = botStick(angle, p->speedtheta);
    *y = -botStick(elevation, p->speedverta);

    if (fabsf(angle) < 42.0f && (!goal || pickup || range > (armed ? 220.0f : 55.0f)))
        buttons |= U_CBUTTONS;
    if (goal == target && target && fabsf(angle) < 8.0f && fabsf(elevation) < 10.0f &&
        (armed || range < 75.0f) && (bot->tick + seat * 3) % 18 < 5)
        buttons |= Z_TRIG;
    if ((!goal && (buttons & U_CBUTTONS) && bot->tick % 12 == 0 &&
            !clearAhead(p->prop, p->vv_theta, BOT_BLOCKERS) &&
            clearAhead(p->prop, p->vv_theta, BOT_BLOCKERS & ~CDTYPE_DOORS)) ||
        (armed && p->hands[GUNRIGHT].weapon_ammo_in_magazine == 0 && bot->tick % 30 == 0))
        buttons |= B_BUTTON;
    if (!armed && bot->tick % 30 == 0)
        buttons |= A_BUTTON;
    return buttons;
}

unsigned mpBotsPad(int seat, signed char *x, signed char *y)
{
    u32 sample = (u32)SDL_AtomicGet(&pads[seat]);
    *x = (s8)(sample >> 16);
    *y = (s8)(sample >> 24);
    return sample & 0xffff;
}

int mpBotsView(int rect[4])
{
    if (!mpBotsActive() || lvlGetCurrentStageToLoad() != stage || getPlayerCount() < 2)
        return 0;
    const struct player *p = g_playerPointers[0];
    if (!p || p->viewx <= 0 || p->viewy <= 0)
        return 0;
    rect[0] = p->viewleft;
    rect[1] = p->viewtop;
    rect[2] = p->viewx;
    rect[3] = p->viewy;
    return 1;
}
