// Indonesian / English, shared by the overlay and the gallery (config/nxrec/lang.txt).
#pragma once
static int g_lang = 0;   // 0 = Indonesia, 1 = English
#define TR(id, en) (g_lang ? (en) : (id))
