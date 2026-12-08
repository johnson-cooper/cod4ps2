/* Generated from cod4-decomp crates/net/src/ps.rs (PlayerState wire table, in wire order). SPDX-License-Identifier: GPL-3.0-only */
#ifndef PS_FIELDS_H
#define PS_FIELDS_H

enum { PSK_BITS = 0, PSK_SBITS = 1, PSK_FLOAT = 2 };
typedef struct { unsigned char kind, bits; } PsField;

enum {
    PSF_COMMAND_TIME = 0,
    PSF_PM_TYPE = 1,
    PSF_BOB_CYCLE = 2,
    PSF_PM_FLAGS = 3,
    PSF_PM_TIME = 4,
    PSF_ORIGIN_0 = 5,
    PSF_ORIGIN_1 = 6,
    PSF_ORIGIN_2 = 7,
    PSF_VELOCITY_0 = 8,
    PSF_VELOCITY_1 = 9,
    PSF_VELOCITY_2 = 10,
    PSF_OLD_VELOCITY_0 = 11,
    PSF_OLD_VELOCITY_1 = 12,
    PSF_FOLIAGE_SOUND_TIME = 13,
    PSF_GRAVITY = 14,
    PSF_LEANF = 15,
    PSF_SPEED = 16,
    PSF_DELTA_ANGLES_0 = 17,
    PSF_DELTA_ANGLES_1 = 18,
    PSF_DELTA_ANGLES_2 = 19,
    PSF_GROUND_ENTITY_NUM = 20,
    PSF_LADDER_VEC_0 = 21,
    PSF_LADDER_VEC_1 = 22,
    PSF_LADDER_VEC_2 = 23,
    PSF_JUMP_TIME = 24,
    PSF_JUMP_ORIGIN_Z = 25,
    PSF_DAMAGE_TIMER = 26,
    PSF_DAMAGE_COUNT = 27,
    PSF_DAMAGE_EVENT = 28,
    PSF_DAMAGE_YAW = 29,
    PSF_DAMAGE_PITCH = 30,
    PSF_WEAPON_ANIM = 31,
    PSF_HOLD_BREATH_SCALE = 32,
    PSF_HOLD_BREATH_TIMER = 33,
    PSF_MOVEMENT_DIR = 34,
    PSF_E_FLAGS = 35,
    PSF_OTHER_FLAGS = 36,
    PSF_CLIENT_NUM = 37,
    PSF_EVENT_SEQUENCE = 38,
    PSF_EVENTS_0 = 39,
    PSF_EVENTS_1 = 40,
    PSF_EVENTS_2 = 41,
    PSF_EVENTS_3 = 42,
    PSF_EVENT_PARMS_0 = 43,
    PSF_EVENT_PARMS_1 = 44,
    PSF_EVENT_PARMS_2 = 45,
    PSF_EVENT_PARMS_3 = 46,
    PSF_WEAPON = 47,
    PSF_WEAPON_STATE = 48,
    PSF_WEAPON_TIME = 49,
    PSF_WEAPON_DELAY = 50,
    PSF_WEAPON_FLAGS = 51,
    PSF_WEAPON_POS_FRAC = 52,
    PSF_ADS_DELAY_TIME = 53,
    PSF_VIEWMODEL_INDEX = 54,
    PSF_VIEWANGLES_0 = 55,
    PSF_VIEWANGLES_1 = 56,
    PSF_VIEWANGLES_2 = 57,
    PSF_VIEW_HEIGHT_TARGET = 58,
    PSF_VIEW_HEIGHT_CURRENT = 59,
    PSF_VIEW_HEIGHT_LERP_TIME = 60,
    PSF_VIEW_HEIGHT_LERP_TARGET = 61,
    PSF_VIEW_HEIGHT_LERP_DOWN = 62,
    PSF_VIEW_ANGLE_CLAMP_BASE_0 = 63,
    PSF_VIEW_ANGLE_CLAMP_BASE_1 = 64,
    PSF_VIEW_ANGLE_CLAMP_RANGE_0 = 65,
    PSF_VIEW_ANGLE_CLAMP_RANGE_1 = 66,
    PSF_DOF_NEAR_START = 67,
    PSF_DOF_NEAR_END = 68,
    PSF_DOF_FAR_START = 69,
    PSF_DOF_FAR_END = 70,
    PSF_DOF_NEAR_BLUR = 71,
    PSF_DOF_FAR_BLUR = 72,
    PSF_DOF_VIEWMODEL_START = 73,
    PSF_DOF_VIEWMODEL_END = 74,
    PSF_DEAD_YAW = 75,
    PSF_HEALTH = 76,
    PSF_MAX_HEALTH = 77,
    PSF_SPAWN_COUNT = 78,
    PSF_PRONE_DIRECTION = 79,
    PSF_PRONE_DIRECTION_PITCH = 80,
    PSF_PRONE_TORSO_PITCH = 81,
    PSF_SPRINT_STATE_SPRINT_BUTTON_UP_REQUIRED = 82,
    PSF_SPRINT_STATE_SPRINT_DELAY = 83,
    PSF_SPRINT_STATE_LAST_SPRINT_START = 84,
    PSF_SPRINT_STATE_LAST_SPRINT_END = 85,
    PSF_SPRINT_STATE_SPRINT_START_MAX_LENGTH = 86,
    PSF_TORSO_PITCH = 87,
    PSF_WAIST_PITCH = 88,
    PSF_MOVE_SPEED_SCALE_MULTIPLIER = 89,
    PSF_MANTLE_STATE_YAW = 90,
    PSF_MANTLE_STATE_TIMER = 91,
    PSF_MANTLE_STATE_TRANS_INDEX = 92,
    PSF_MANTLE_STATE_FLAGS = 93,
    PSF_MELEE_CHARGE_YAW = 94,
    PSF_MELEE_CHARGE_DIST = 95,
    PSF_MELEE_CHARGE_TIME = 96,
    PSF_PERKS = 97,
    PSF_AIM_SPREAD_SCALE = 98,
    PSF_WEAPON_SHOT_COUNT = 99,
    PSF_OFFHAND_INDEX = 100,
    PSF_OFFHAND_SECONDARY = 101,
    PSF_GRENADE_TIME_LEFT = 102,
    PSF_THROW_BACK_GRENADE_OWNER = 103,
    PSF_THROW_BACK_GRENADE_TIME_LEFT = 104,
    PSF_WEAPON_RESTRICT_KICK_TIME = 105,
    PSF_SPREAD_OVERRIDE = 106,
    PSF_SPREAD_OVERRIDE_STATE = 107,
    PSF_CURSOR_HINT_ENT_INDEX = 108,
    PSF_CURSOR_HINT = 109,
    PSF_CURSOR_HINT_STRING = 110,
    PSF_ACTION_SLOT_TYPE_0 = 111,
    PSF_ACTION_SLOT_TYPE_1 = 112,
    PSF_ACTION_SLOT_TYPE_2 = 113,
    PSF_ACTION_SLOT_TYPE_3 = 114,
    PSF_ACTION_SLOT_PARAM_0 = 115,
    PSF_ACTION_SLOT_PARAM_1 = 116,
    PSF_ACTION_SLOT_PARAM_2 = 117,
    PSF_ACTION_SLOT_PARAM_3 = 118,
    PSF_LOC_SELECTION = 119,
    PSF_LOC_RADIUS = 120,
    PSF_RADAR_ENABLED = 121,
    PSF_COUNT = 122
};

static const PsField PS_FIELDS[PSF_COUNT] = {
    { PSK_SBITS, 32 },   /* command_time */
    { PSK_BITS, 4 },   /* pm_type */
    { PSK_BITS, 8 },   /* bob_cycle */
    { PSK_BITS, 21 },   /* pm_flags */
    { PSK_SBITS, 24 },   /* pm_time */
    { PSK_FLOAT, 0 },   /* origin[0] */
    { PSK_FLOAT, 0 },   /* origin[1] */
    { PSK_FLOAT, 0 },   /* origin[2] */
    { PSK_FLOAT, 0 },   /* velocity[0] */
    { PSK_FLOAT, 0 },   /* velocity[1] */
    { PSK_FLOAT, 0 },   /* velocity[2] */
    { PSK_FLOAT, 0 },   /* old_velocity[0] */
    { PSK_FLOAT, 0 },   /* old_velocity[1] */
    { PSK_SBITS, 32 },   /* foliage_sound_time */
    { PSK_SBITS, 16 },   /* gravity */
    { PSK_FLOAT, 0 },   /* leanf */
    { PSK_SBITS, 16 },   /* speed */
    { PSK_FLOAT, 0 },   /* delta_angles[0] */
    { PSK_FLOAT, 0 },   /* delta_angles[1] */
    { PSK_FLOAT, 0 },   /* delta_angles[2] */
    { PSK_BITS, 10 },   /* ground_entity_num */
    { PSK_FLOAT, 0 },   /* ladder_vec[0] */
    { PSK_FLOAT, 0 },   /* ladder_vec[1] */
    { PSK_FLOAT, 0 },   /* ladder_vec[2] */
    { PSK_SBITS, 32 },   /* jump_time */
    { PSK_FLOAT, 0 },   /* jump_origin_z */
    { PSK_SBITS, 32 },   /* damage_timer */
    { PSK_BITS, 7 },   /* damage_count */
    { PSK_BITS, 8 },   /* damage_event */
    { PSK_BITS, 8 },   /* damage_yaw */
    { PSK_BITS, 8 },   /* damage_pitch */
    { PSK_BITS, 10 },   /* weapon_anim */
    { PSK_FLOAT, 0 },   /* hold_breath_scale */
    { PSK_BITS, 16 },   /* hold_breath_timer */
    { PSK_SBITS, 8 },   /* movement_dir */
    { PSK_BITS, 32 },   /* e_flags */
    { PSK_BITS, 5 },   /* other_flags */
    { PSK_BITS, 10 },   /* client_num */
    { PSK_BITS, 8 },   /* event_sequence */
    { PSK_BITS, 8 },   /* events[0] */
    { PSK_BITS, 8 },   /* events[1] */
    { PSK_BITS, 8 },   /* events[2] */
    { PSK_BITS, 8 },   /* events[3] */
    { PSK_BITS, 8 },   /* event_parms[0] */
    { PSK_BITS, 8 },   /* event_parms[1] */
    { PSK_BITS, 8 },   /* event_parms[2] */
    { PSK_BITS, 8 },   /* event_parms[3] */
    { PSK_BITS, 9 },   /* weapon */
    { PSK_BITS, 6 },   /* weapon_state */
    { PSK_SBITS, 24 },   /* weapon_time */
    { PSK_SBITS, 24 },   /* weapon_delay */
    { PSK_BITS, 12 },   /* weapon_flags */
    { PSK_FLOAT, 0 },   /* weapon_pos_frac */
    { PSK_SBITS, 32 },   /* ads_delay_time */
    { PSK_BITS, 9 },   /* viewmodel_index */
    { PSK_FLOAT, 0 },   /* viewangles[0] */
    { PSK_FLOAT, 0 },   /* viewangles[1] */
    { PSK_FLOAT, 0 },   /* viewangles[2] */
    { PSK_SBITS, 16 },   /* view_height_target */
    { PSK_FLOAT, 0 },   /* view_height_current */
    { PSK_SBITS, 32 },   /* view_height_lerp_time */
    { PSK_SBITS, 16 },   /* view_height_lerp_target */
    { PSK_BITS, 1 },   /* view_height_lerp_down */
    { PSK_FLOAT, 0 },   /* view_angle_clamp_base[0] */
    { PSK_FLOAT, 0 },   /* view_angle_clamp_base[1] */
    { PSK_FLOAT, 0 },   /* view_angle_clamp_range[0] */
    { PSK_FLOAT, 0 },   /* view_angle_clamp_range[1] */
    { PSK_FLOAT, 0 },   /* dof_near_start */
    { PSK_FLOAT, 0 },   /* dof_near_end */
    { PSK_FLOAT, 0 },   /* dof_far_start */
    { PSK_FLOAT, 0 },   /* dof_far_end */
    { PSK_FLOAT, 0 },   /* dof_near_blur */
    { PSK_FLOAT, 0 },   /* dof_far_blur */
    { PSK_FLOAT, 0 },   /* dof_viewmodel_start */
    { PSK_FLOAT, 0 },   /* dof_viewmodel_end */
    { PSK_SBITS, 16 },   /* dead_yaw */
    { PSK_SBITS, 16 },   /* health */
    { PSK_SBITS, 16 },   /* max_health */
    { PSK_BITS, 16 },   /* spawn_count */
    { PSK_FLOAT, 0 },   /* prone_direction */
    { PSK_FLOAT, 0 },   /* prone_direction_pitch */
    { PSK_FLOAT, 0 },   /* prone_torso_pitch */
    { PSK_BITS, 1 },   /* sprint_state.sprint_button_up_required */
    { PSK_BITS, 1 },   /* sprint_state.sprint_delay */
    { PSK_SBITS, 32 },   /* sprint_state.last_sprint_start */
    { PSK_SBITS, 32 },   /* sprint_state.last_sprint_end */
    { PSK_SBITS, 32 },   /* sprint_state.sprint_start_max_length */
    { PSK_FLOAT, 0 },   /* torso_pitch */
    { PSK_FLOAT, 0 },   /* waist_pitch */
    { PSK_FLOAT, 0 },   /* move_speed_scale_multiplier */
    { PSK_FLOAT, 0 },   /* mantle_state.yaw */
    { PSK_SBITS, 32 },   /* mantle_state.timer */
    { PSK_SBITS, 16 },   /* mantle_state.trans_index */
    { PSK_BITS, 8 },   /* mantle_state.flags */
    { PSK_FLOAT, 0 },   /* melee_charge_yaw */
    { PSK_SBITS, 16 },   /* melee_charge_dist */
    { PSK_SBITS, 32 },   /* melee_charge_time */
    { PSK_BITS, 32 },   /* perks */
    { PSK_FLOAT, 0 },   /* aim_spread_scale */
    { PSK_SBITS, 8 },   /* weapon_shot_count */
    { PSK_BITS, 9 },   /* offhand_index */
    { PSK_BITS, 2 },   /* offhand_secondary */
    { PSK_SBITS, 32 },   /* grenade_time_left */
    { PSK_BITS, 10 },   /* throw_back_grenade_owner */
    { PSK_SBITS, 32 },   /* throw_back_grenade_time_left */
    { PSK_SBITS, 32 },   /* weapon_restrict_kick_time */
    { PSK_SBITS, 32 },   /* spread_override */
    { PSK_BITS, 2 },   /* spread_override_state */
    { PSK_BITS, 10 },   /* cursor_hint_ent_index */
    { PSK_BITS, 8 },   /* cursor_hint */
    { PSK_SBITS, 8 },   /* cursor_hint_string */
    { PSK_BITS, 2 },   /* action_slot_type[0] */
    { PSK_BITS, 2 },   /* action_slot_type[1] */
    { PSK_BITS, 2 },   /* action_slot_type[2] */
    { PSK_BITS, 2 },   /* action_slot_type[3] */
    { PSK_BITS, 9 },   /* action_slot_param[0] */
    { PSK_BITS, 9 },   /* action_slot_param[1] */
    { PSK_BITS, 9 },   /* action_slot_param[2] */
    { PSK_BITS, 9 },   /* action_slot_param[3] */
    { PSK_BITS, 9 },   /* loc_selection */
    { PSK_BITS, 6 },   /* loc_radius */
    { PSK_BITS, 1 },   /* radar_enabled */
};

#endif
