#ifndef BAD_PUBLIC_HEADER_LEAKS_H
#define BAD_PUBLIC_HEADER_LEAKS_H

#include <sqlite3.h>
#include <cjson/cJSON.h>
#include "shmring.h"

int bad_take(sqlite3 *db);

#endif
