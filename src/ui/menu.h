/* CoD4PS2 - the front-end and in-game menus: find game, connect to a typed address, create a class, barracks, controls, options.
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_MENU_H
#define COD4PS2_MENU_H

#include <gsKit.h>
#include <stddef.h>

#include "network/master_parse.h"
#include "platform/pad.h"
#include "ui/profile.h"

#define MENU_JOIN_LINES 11

typedef enum {
    MENU_NOTHING = 0,
    MENU_CONNECT,     /* join the server in `to` */
    MENU_LEAVE,       /* leave the server */
    MENU_CLASS,       /* spawn with the class now chosen in the profile */
    MENU_TEAM,        /* join the team in `team` */
} MenuAction;

typedef struct {
    MenuAction action;
    NetAddr4 to;
    const char *team;
} MenuResult;

/* `classes` is cod4ps2/classes.tbl (may be NULL: Create a Class then says the file is missing); it is copied.
 * `local` is the server of server.txt ("a.b.c.d[:port]") or "". */
void menu_init(Profile *profile, const char *classes, size_t len, const char *local);
void menu_open_main(void);
void menu_open_pause(void);
void menu_close(void);
/* The server asks for a class: Choose Class with the last choice marked; X gives MENU_CLASS. */
void menu_open_class(void);
/* The join screen: a MENU_CONNECT opens it, the caller says what is happening and closes it when the game starts.
 * O on it gives MENU_LEAVE and goes back to the main menu. */
void menu_open_join(void);
int menu_joining(void);
/* Sets one line of the join screen (row below MENU_JOIN_LINES; "" blanks it). */
void menu_join_line(unsigned row, const char *text);
int menu_active(void);
/* On the main or pause menu itself, not on a screen under it. */
int menu_at_root(void);
/* One frame of input while the menu is up. */
MenuResult menu_input(const PadState *pad, int net_ready);
void menu_draw(GSGLOBAL *gs);
/* The shown name of an item of classes.tbl (for the class screens without ui.hud), or NULL. */
const char *menu_item_name(char kind, unsigned id);
/* 1 once after the profile or an option changed: the caller saves it. */
int menu_take_dirty(void);

#endif
