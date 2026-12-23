// A small game whose rules are in a script

#include <gaylang.h>

#include <stdio.h>

typedef struct Player {
    double x;
    double y;
} Player;

// The scripts know this as `게임.이동`. The VM has already checked the arguments.
static gay_Value move(gay_VM* vm, const gay_Value* arguments, size_t count, void* context) {
    Player* player = context;
    player->x += gay_toNumber(arguments[0]);
    player->y += gay_toNumber(arguments[1]);
    return gay_null();
}

static bool play(gay_VM* vm, const char* rules, Player* player) {
    gay_Value update;
    if (!gay_define(vm, "게임.이동", "(x: 게이숫자, y: 게이숫자) => 보추", move, player)) return false;
    if (!gay_run(vm, rules)) return false;
    if (!gay_getExport(vm, rules, "갱신", "(초: 게이숫자) => 보추", &update)) return false;

    for (int second = 1; second <= 3; second++) {
        const gay_Value argument = gay_number(second);
        if (!gay_call(vm, update, &argument, 1, NULL)) return false;
        printf("%d: x = %g, y = %g\n", second, player->x, player->y);
    }
    return true;
}

int main(int argc, char** argv) {
    if (argc != 2) {
        puts("Usage: game <rules.gay>");
        return 1;
    }
    Player player = {0, 0};
    gay_VM* vm = gay_open();
    const bool isDone = play(vm, argv[1], &player);
    if (!isDone) puts(gay_error(vm));
    gay_close(vm);
    return isDone ? 0 : 1;
}
