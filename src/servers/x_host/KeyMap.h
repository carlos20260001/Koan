/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef X_HOST_KEY_MAP_H
#define X_HOST_KEY_MAP_H


#include <InterfaceDefs.h>
#include <SupportDefs.h>

#include <stdlib.h>

// The keyboard add-on's evdev -> key code table, inverted: B_KEY_DOWN's
// "key" back to the evdev code yserver takes.
#include "LinuxKeycodeMap.h"


static inline uint16
evdev_for_key(int32 key)
{
	static uint16 sTable[256];
	static bool sBuilt = false;
	if (!sBuilt) {
		// Lowest evdev code first: several evdev codes can share one key.
		for (int code = 255; code > 0; code--) {
			if (kEvdevToHaiku[code] != 0)
				sTable[kEvdevToHaiku[code]] = (uint16)code;
		}
		sBuilt = true;
	}
	if (key < 0 || key > 255)
		return 0;
	return sTable[key];
}


// The modifier keys, which come as B_MODIFIERS_CHANGED and not as key
// events: each role's bit, and the evdev code of the physical key the
// active keymap gives that role (a keymap may swap Control and Command).
struct ModifierKey {
	uint32	bit;
	uint16	evdev;
};

static const int kModifierKeyCount = 8;

// Fills `keys` from the active keymap; the default layout's keys where
// the keymap cannot be read.
static inline void
modifier_keys(ModifierKey keys[kModifierKeyCount])
{
	static const ModifierKey kDefaults[kModifierKeyCount] = {
		{ B_LEFT_SHIFT_KEY,		42 },	// KEY_LEFTSHIFT
		{ B_RIGHT_SHIFT_KEY,	54 },	// KEY_RIGHTSHIFT
		{ B_LEFT_CONTROL_KEY,	29 },	// KEY_LEFTCTRL
		{ B_RIGHT_CONTROL_KEY,	97 },	// KEY_RIGHTCTRL
		{ B_LEFT_COMMAND_KEY,	56 },	// KEY_LEFTALT
		{ B_RIGHT_COMMAND_KEY,	100 },	// KEY_RIGHTALT
		{ B_LEFT_OPTION_KEY,	125 },	// KEY_LEFTMETA
		{ B_RIGHT_OPTION_KEY,	126 },	// KEY_RIGHTMETA
	};
	for (int i = 0; i < kModifierKeyCount; i++)
		keys[i] = kDefaults[i];

	key_map* map = NULL;
	char* chars = NULL;
	get_key_map(&map, &chars);
	if (map == NULL) {
		free(chars);
		return;
	}
	const uint32 physical[kModifierKeyCount] = {
		map->left_shift_key, map->right_shift_key,
		map->left_control_key, map->right_control_key,
		map->left_command_key, map->right_command_key,
		map->left_option_key, map->right_option_key,
	};
	for (int i = 0; i < kModifierKeyCount; i++) {
		uint16 code = evdev_for_key((int32)physical[i]);
		if (code != 0)
			keys[i].evdev = code;
	}
	free(map);
	free(chars);
}

static const uint16 kEvdevCapsLock = 58;	// KEY_CAPSLOCK

static const uint16 kButtonLeft = 0x110;	// BTN_LEFT
static const uint16 kButtonRight = 0x111;	// BTN_RIGHT
static const uint16 kButtonMiddle = 0x112;	// BTN_MIDDLE
static const uint16 kButtonSide = 0x113;	// BTN_SIDE
static const uint16 kButtonExtra = 0x114;	// BTN_EXTRA


#endif	// X_HOST_KEY_MAP_H
