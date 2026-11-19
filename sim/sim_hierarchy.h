#ifndef SIM_HIERARCHY_H
#define SIM_HIERARCHY_H

// Variadic macro to simplify accessing M90 core signals through the sim_top
// wrapper.
// Usage: M90_SIGNAL(sound, sound_ram_rom, ram) -> sim_top__DOT__m90_inst__DOT__sound__DOT__sound_ram_rom__DOT__ram
// Usage: M90_SIGNAL(paused)            -> sim_top__DOT__m90_inst__DOT__paused

#define M90_SIGNAL_1(a) sim_top__DOT__m90_inst__DOT__##a
#define M90_SIGNAL_2(a, b) sim_top__DOT__m90_inst__DOT__##a##__DOT__##b
#define M90_SIGNAL_3(a, b, c) sim_top__DOT__m90_inst__DOT__##a##__DOT__##b##__DOT__##c
#define M90_SIGNAL_4(a, b, c, d) sim_top__DOT__m90_inst__DOT__##a##__DOT__##b##__DOT__##c##__DOT__##d
#define M90_SIGNAL_5(a, b, c, d, e) sim_top__DOT__m90_inst__DOT__##a##__DOT__##b##__DOT__##c##__DOT__##d##__DOT__##e

// Count arguments macro
#define _M90_GET_ARG_COUNT(...) _M90_GET_ARG_COUNT_IMPL(__VA_ARGS__, 5, 4, 3, 2, 1, 0)
#define _M90_GET_ARG_COUNT_IMPL(_1, _2, _3, _4, _5, N, ...) N

// Main macro that dispatches to the correct arity version
#define M90_SIGNAL(...) _M90_SIGNAL_DISPATCH(_M90_GET_ARG_COUNT(__VA_ARGS__), __VA_ARGS__)
#define _M90_SIGNAL_DISPATCH(N, ...) _M90_SIGNAL_CONCAT(M90_SIGNAL_, N)(__VA_ARGS__)
#define _M90_SIGNAL_CONCAT(a, b) a##b

#define G_M90_SIGNAL(...) gSimCore.mTop->rootp->_M90_SIGNAL_DISPATCH(_M90_GET_ARG_COUNT(__VA_ARGS__), __VA_ARGS__)

#endif // SIM_HIERARCHY_H
