#pragma once
// Mod textures bigger than the disc's (mods_split.cpp, docs/184 stage 3a): stand-ins at the disc's size for the game,
// the full textures in a store the renderer draws from (ps3recomp's texture pack, RSX_TEXTURE_PACK).
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace ui::mods_split {

// The derived files' folder: DES_MODS_SPLIT_DIR, else <data folder>\mod_textures; empty when nothing is kept.
std::filesystem::path folder();

// For the mods in use (mods::in_use): the stand-ins and the store, brought up to date, then PS3_VFS_MODS with the
// stand-ins' folder first and RSX_TEXTURE_PACK the store. Nothing with DES_MODS_SPLIT=0, or when RSX_TEXTURE_PACK is
// set already (another pack). `merged`: the folder of files the merge gave (mods_merge.cpp, run before this), when
// there is one: they are split too, as the first mod's, so the mods' own copies of them are left alone.
void run(const std::filesystem::path& merged = {});
// What run() set, taken back (why: the renderer has no texture pack): the game loads the mods' textures whole.
void undo(const char* why);

// ps3recomp's rsx_texture_pack_hash: the hash in a pack file's name, of a texture's level 0.
std::uint64_t pack_hash(const std::uint8_t* data, std::size_t bytes);

// One mod file (a TPF or a BND3 of TPFs, a DCX or not) against the disc's same file: its textures bigger than the
// disc's of the same name become stand-ins, the full ones DDS files in `store` (their names into storeNames), and
// `out` the file to give the game (a DFLT DCX when the mod's was a DCX). False when no texture was split.
bool split_file(const std::filesystem::path& modFile, const std::filesystem::path& discFile,
                const std::filesystem::path& store, std::vector<std::uint8_t>& out,
                std::vector<std::string>& storeNames);

}  // namespace ui::mods_split
