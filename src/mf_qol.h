// mf_qol.h - optional gameplay and sound quality-of-life changes.
//
//   skip_adam          Start ends a Navigation conversation (ADAM, Samus or
//                      the Federation) at once; the music changes still in
//                      its text run first. Prompts take their default.
//   skip_monologue     Start skips Samus's monologue cutscenes (opening and
//                      ending, elevator rides, the Federation message).
//   morph_ball_idle    On the ground the Morph Ball stops rolling in place when
//                      Samus is not moving, holding the frame it was on; it
//                      rolls while moving left or right and spins in the air.
//   charge_spin        Releasing a charged shot no longer breaks a spin jump,
//                      wall jump, Space Jump or Screw Attack.
//   bomb_jump          Infinite Bomb Jump: a bomb that hits the Morph Ball in
//                      mid-air bounces it as high as one on the ground.
//   landing_momentum   Landing with a direction held keeps the horizontal
//                      speed (running, or rolling in Morph Ball).
//   single_wall_jump   During a wall jump, pressing back toward the wall
//                      returns control at once, so one wall can be climbed.
//                      Wall jumps also work in Screw Attack, which the
//                      game otherwise turns off once Space Jump is owned.
//   zazabi_weapons     Zazabi is hurt by every missile (Super, Ice, Diffusion)
//                      and every charged beam, not just the Missile and the
//                      charged Charge Beam.
//   normal_beam_charge The beam charges without the Charge Beam item.
//
// Every change is a hook on the US instruction it changes, checked against
// the original bytes first, so
// a randomizer seed that rewrote a site keeps that one change off. Single
// player only.
#pragma once

#include <cstddef>
#include <cstdint>

struct MfQolOptions {
    bool skip_adam = true;
    bool morph_ball_idle = true;
    bool charge_spin = true;
    bool bomb_jump = true;
    bool landing_momentum = true;
    bool single_wall_jump = true;
    bool zazabi_weapons = true;
    bool normal_beam_charge = true;
    bool skip_monologue = true;
};

// config.ini key for each option, in MfQolOptions order.
extern const char* const kMfQolKeys[9];

// Reads the options from config.ini's [MetroidFusion] section (missing keys
// keep their defaults).
MfQolOptions mf_qol_read(const char* config_path);

// Called from mf_solo_rom_init.
void mf_qol_init(const std::uint8_t* rom, std::size_t size, const MfQolOptions& options);
