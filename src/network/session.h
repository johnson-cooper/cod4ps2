/* Client side of an established connection: the bit-level message format of cod4-decomp's net::session (client -> server: qport,
 * reliable ack + block, snapshot ack, newest usercmd number and usercmds, voice; server -> client: reliable ack, reliable block, optional
 * snapshot, voice). Written for the keep-alive subset: the server's reliable commands are taken and acknowledged, snapshots are not decoded
 * yet (snapshot ack stays 0, which asks the server for full snapshots) and the client sends no usercmds yet. No allocation.
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef SESSION_H
#define SESSION_H
#include <stddef.h>
#include <stdint.h>

#define SESSION_HUD 24       /* hud elements kept from a snapshot */
#define SESSION_SCORES 24    /* scoreboard rows kept */
#define SESSION_CLIENTS 64
#define SESSION_BLASTS 24    /* grenades in flight, explosions and smoke clouds kept from a snapshot */
#define SESSION_KILLS 4      /* newest kills kept for the feed */
#define SESSION_ENTS 96      /* entities kept from a snapshot */
#define SESSION_SHOTS 8      /* newest shots of other players kept to be heard */
#define SESSION_CMD_MAX 96   /* longest reliable command text kept for display and sent */
#define SESSION_OUT_MAX 8    /* reliable commands the client can have unacknowledged */
#define SESSION_REDUNDANT 3  /* usercmds per client message (the newest plus repeats) */

/* usercmd_t as the wire carries it (sim::pm::UserCmd). angles are 16-bit fixed point (360 / 65536 degrees). */
struct SessHud { uint8_t kind, align_org, align_screen, color[4]; uint16_t text, label; float x, y, z, font_scale, value; int32_t time;
    /* the scripts' "pulse" effect: written at fx_birth (server ms, 0 none), gone fx_decay_at + fx_decay_ms later */
    int32_t fx_birth; uint16_t fx_decay_at, fx_decay_ms; };

/* what: 1 a missile in flight, 2 an explosion event (acted on once per num and seq), 3 a standing smoke cloud.
 * start is the server time a smoke cloud went off. */
struct SessBlast { uint16_t num, weapon, client; uint8_t what, seq; float origin[3], velocity[3]; int32_t start; };
struct SessEnt { uint16_t num, model, client; uint8_t etype; float origin[3], yaw, velocity[3]; uint32_t eflags, pm_flags; uint8_t weapon_state; };

typedef struct {
    int32_t server_time, buttons, angles[3];
    uint8_t weapon, offhand_index;
    int8_t forwardmove, rightmove, upmove, pitchmove, yawmove;
    float gun_pitch, gun_yaw, gun_offset[3], melee_charge_yaw;
    uint8_t melee_charge_dist;
    int8_t selected_location[2];
} UserCmd;

typedef struct {
    uint16_t qport;
    uint32_t rel_received;      /* highest server reliable command taken (sent back as the ack) */
    uint32_t cmds_taken;        /* reliable commands taken so far */
    uint32_t messages;          /* server messages parsed */
    char last_cmd[SESSION_CMD_MAX];
    void (*on_cmd)(const char *text, uint32_t len);   /* optional: called for every new server reliable command (not NUL-terminated beyond len) */
    int server_id, have_server_id;    /* sv_serverid from configstring 1: menu responses must carry it */
    char open_menu[48];               /* newest menu the server asked to open (openmenu "name" ...) */
    uint32_t menu_seq;                /* counts openmenu commands */
    int snapshot_seen;          /* the last server message carried a snapshot */
    /* The newest decoded snapshot header and player state (full snapshots only: we acknowledge 0, so the server never sends a delta). */
    uint32_t snap_num, snaps_ok, snaps_bad;
    int32_t snap_time;
    float origin[3], velocity[3], viewangles[3];
    float delta_angles[3];
    /* entities of the last full snapshot (players, corpses, script models, brush models; at most SESSION_ENTS kept) */
    uint32_t hud_count, obj_active, ui_ok, ui_bad;
    int follow;                    /* the snapshot follows another player */
    char loc[512][40];             /* localized strings: configstrings 309.. (cut to 39 characters) */
    char names[SESSION_CLIENTS][20];   /* player names: client-info configstrings 2315.. */
    uint8_t team[SESSION_CLIENTS];     /* from the same strings: 1 axis, 2 allies, 3 spectator, 0 none */
    struct { uint16_t client; int32_t score, ping, deaths, kills, assists, team; } scores[SESSION_SCORES];   /* the last `scores` reply, in the server's order; team 1 axis, 2 allies, 3 spectator */
    uint32_t n_scores;
    struct SessHud hud[SESSION_HUD];
    uint32_t n_hud;
    int32_t score_allies, score_axis, game_end_ms;   /* configstrings 4, 5 and 11 */
    uint32_t map_seq;               /* counts server `map` commands (a new level) */
    char map_name[32];
    int32_t prev_snap_time;
    uint32_t n_prev;
    struct SessEnt prev_ents[SESSION_ENTS];   /* the entities of the snapshot before, for interpolation */
    uint32_t n_ents, ents_total, ents_ok, ents_bad, actors_total;
    struct SessEnt ents[SESSION_ENTS];
    struct SessBlast blasts[SESSION_BLASTS];
    uint32_t n_blasts;
    uint32_t shock_seq;              /* counts shellshocks: the `shellshock` command, or the player state's on CoD4x */
    uint8_t shock_kind;              /* 0 ended, 1 flashbang, 2 concussion grenade, 3 other */
    int32_t shock_ms;
    uint8_t slot_type[4];            /* d-pad action slots: 1 a weapon, 2 alternate mode, 3 night vision */
    uint16_t slot_param[4];          /* the weapon of a type 1 slot */
    uint32_t weap_flags, perks;      /* playerstate weapon flags (0x40 night vision worn) and perk bits */
    int32_t health, command_time;
    /* hits taken: damage_event counts them; count is the percent of full health lost; the yaw byte (256 per turn) is the way the
     * blow travelled, 255/255 with pitch when it has no direction */
    uint32_t damage_event, damage_count, damage_yaw, damage_pitch;
    struct { uint16_t killer, victim, weapon; uint8_t headshot, melee; } kills[SESSION_KILLS];   /* `obit` commands; slot kill_seq % SESSION_KILLS is next */
    uint32_t kill_seq;
    struct { uint16_t weapon, client; float origin[3]; } shots[SESSION_SHOTS];   /* slot shot_seq % SESSION_SHOTS is next */
    uint32_t shot_seq;
    /* the hitmarker: the damage script shows the material "damage_feedback" and fades it out. hit_mat is that material's index (0 until
     * the server names it), hit_seq counts hits dealt, hit_ms is how long the newest one fades */
    uint32_t hit_mat, hit_seq;
    int32_t hit_start, hit_ms;
    /* movement state of the snapshot's player, for prediction */
    uint32_t pm_type, pm_flags, ground_entity;
    int32_t jump_time, speed, sprint_up_required, sprint_delay, sprint_start, sprint_end, sprint_start_max;
    float old_velocity[2], move_speed_scale;
    uint32_t client_num;   /* playerstate: whose eyes the snapshot is from (own client number, or the followed player's) */
    float view_height;   /* eye height above the origin (inches): 60 standing, less crouched or prone */
    float ads_frac;   /* weapon position fraction: 0 hip, 1 aimed down sights */
    float hold_breath;   /* how much the scope sways: 1 breathing, towards 0 while the breath is held */
    uint8_t bob_cycle;   /* the step phase of walking, 0..255 for one cycle */
    uint8_t feel_ok;     /* the two above came from the server */
    uint32_t weapon_state;   /* playerstate weapon state (ready, fire, reload, melee ...) */
    uint32_t ps_weapon;   /* playerstate weapon index the server says is held */
    uint8_t ps_camo;      /* which model of it the server says it has: 0 plain, 1..6 a camouflage */
    /* the server's "take this weapon in hand" (after a pickup or a script's switch): the newest, and how many have come */
    uint32_t weapon_asked, weapon_ask_seq;
    uint32_t inv_owned[8], inv_selected;   /* owned-weapon bitset words and the selected weapon index */
    int32_t inv_ammo[128], inv_clip[128];   /* weapon inventory words (stock by ammo type, rounds by clip type); the weapon->type map is the server's table, not known here */
    /* client -> server reliable commands (strings) and the newest usercmds */
    char out_cmd[SESSION_OUT_MAX][SESSION_CMD_MAX];
    uint32_t out_pending, out_acked;
    UserCmd cmds[SESSION_REDUNDANT];
    uint32_t n_cmds, next_cmd;
} Session;

void session_init(Session *s, uint16_t qport);
/* One configstring the server set: team scores, the end of the game, localized strings, materials, client info. */
void session_configstring(Session *s, int index, const char *value);
/* Parses one server message (the netchan payload): the reliable commands, then the snapshot header and player state if present (the rest of
 * the snapshot - weapon inventory, entities, hud - is not decoded yet). Returns 1 if the reliable part was well formed. */
int session_on_message(Session *s, const uint8_t *msg, uint32_t len);
/* Queues a reliable command for the server ("statsdone", "mr 7 team_marinesopfor autoassign", ...). Returns 0 if the queue is full. */
int session_command(Session *s, const char *text);
/* The knife lunge: the PC game tells the server which way and how far the enemy in front of the player is, and without
 * it a swing only reaches what is at arm's length. yaw is the view's, in degrees. 1 if there is an enemy to lunge at,
 * with its direction (degrees) and distance (units) for UserCmd's melee_charge fields. */
int session_melee_target(const Session *s, float yaw, float *charge_yaw, uint8_t *charge_dist);
/* Records one usercmd to send (the newest SESSION_REDUNDANT are repeated in every message). */
void session_push_cmd(Session *s, const UserCmd *c);
/* Builds the client message (netchan payload). Returns its length, or 0 if cap is too small. */
uint32_t session_build(const Session *s, uint8_t *out, uint32_t cap);

#endif
