/* CoD4PS2 - how the class screens and the barracks look: loadouts with the weapons' pictures and perk icons, the list
 * of what a slot can hold with what is still locked, and the rank. ui/menu keeps the state and the input.
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_CLASSMENU_H
#define COD4PS2_CLASSMENU_H

#include <gsKit.h>

#include "ui/profile.h"

/* The rows of a class, in the order of the profile's fields after CF_SET. */
enum { ROW_PRIMARY = 0, ROW_PRIMARY_ATT, ROW_SECONDARY, ROW_SECONDARY_ATT, ROW_PERK1, ROW_PERK2, ROW_PERK3, ROW_GRENADE, ROW_CAMO, CLASS_ROWS };

#define PERK_NONE 190
#define PERK_LAUNCHER 191
#define PICK_ROWS 12          /* options on screen at once */

/* Choose Class (count 10: five custom and five default) or Create a Class (count 5). */
void classmenu_loadouts(GSGLOBAL *gs, const Profile *pf, int count, int cursor);
void classmenu_edit(GSGLOBAL *gs, const Profile *pf, int editing, int cursor);
/* The options of one row; `top` is the first on screen. */
void classmenu_pick(GSGLOBAL *gs, const Profile *pf, int editing, int row, const int *option, int n, int cursor, int top);
void classmenu_barracks(GSGLOBAL *gs, const Profile *pf);

/* The rank (from 0) needed for value v in a row of a class holding `weapon` in the slot above (attachment rows). */
unsigned classmenu_need(int row, int v, int weapon);
/* The rank needed to use class 0..9. */
unsigned classmenu_class_need(int c);
/* Whether the player's rank does not yet reach `need`. */
int classmenu_locked(const Profile *pf, unsigned need);
/* Whether value v of a row is still closed to the player (camouflages open by rank or headshots). */
int classmenu_value_locked(const Profile *pf, int row, int v, int weapon);

#endif
