#pragma once
// 1 for Spanish: notifications and the /app page. Set with a line "lang=es" in state.txt.
// The phone remote follows the phone's own language.
void lang_set_dir(const char *data_dir);
int lang_es(void);
#define L(es, en) (lang_es() ? (es) : (en))
