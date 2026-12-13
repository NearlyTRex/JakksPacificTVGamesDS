// license:GPL-2.0+
// copyright-holders:Team Europe
/* stand-in for libnds' internal header (only is_nocashgba() is used by the SD driver) */
#pragma once
#include <stdbool.h>
static inline bool is_nocashgba(void) { return false; }
