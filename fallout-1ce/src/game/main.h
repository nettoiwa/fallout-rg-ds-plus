#ifndef FALLOUT_GAME_MAIN_H_
#define FALLOUT_GAME_MAIN_H_

namespace fallout {

extern int main_game_paused;

bool main_is_in_game();
int gnw_main(int argc, char** argv);

} // namespace fallout

#endif /* FALLOUT_GAME_MAIN_H_ */
