/* BCJS30022, the Japanese disc with its 1.04 update: its address for every BLUS30443 address the port uses
 * (des_region.h). Sorted by the US address; one line per address. 0xFFFFFFFF: this program has no such thing
 * (only code that runs on the other discs uses it).
 * tools/region/region_table.py checks that every address in the port is here (CI). */
DES_REGION_ADDR(0x000112E8, 0x000112E8)  /* hook des_body_sample */
DES_REGION_ADDR(0x00011720, 0x00011720)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x00011768, 0x00011768)  /* hook des_kf_target */
DES_REGION_ADDR(0x00013874, 0xFFFFFFFF)  /* data kOnlineTagCases */
DES_REGION_ADDR(0x0001BB38, 0x00019968)  /* hook des_dbgmenu_hook: the frame function's emptied debug menu call (0x00015A50 is a blr) */
DES_REGION_ADDR(0x00020F44, 0x0001DF1C)  /* hook des_dbgmenu_hook: create_debug_menu (0x00015A58) has returned the menu */
DES_REGION_ADDR(0x00023750, 0x00021948)  /* call */
DES_REGION_ADDR(0x00028ED8, 0x00026A20)  /* call des_sound_banks: the bank's name (string, format, ID) */
DES_REGION_ADDR(0x0002F270, 0x0002CDB8)  /* hook des_vram_heap: lis r3,0x0F80, LOCAL's size */
DES_REGION_ADDR(0x0003167C, 0x0002F1C4)  /* hook des_heap_size: MO's lis, the size it takes */
DES_REGION_ADDR(0x000316C4, 0x0002F20C)  /* hook des_heap_size: MO's lis, its arena's size */
DES_REGION_ADDR(0x00031730, 0x0002F278)  /* hook des_heap_size: MO's lis, the size recorded */
DES_REGION_ADDR(0x00031874, 0x0002F3BC)  /* hook des_heap_size: TEMP's lis, the size it takes */
DES_REGION_ADDR(0x000318BC, 0x0002F404)  /* hook des_heap_size: TEMP's lis, its arena's size */
DES_REGION_ADDR(0x00031928, 0x0002F470)  /* hook des_heap_size: TEMP's lis, the size recorded */
DES_REGION_ADDR(0x00031A14, 0x0002F55C)  /* hook des_heap_size: HAVOK's lis, the size it takes */
DES_REGION_ADDR(0x00031A5C, 0x0002F5A4)  /* hook des_heap_size: HAVOK's lis, its arena's size */
DES_REGION_ADDR(0x00031AC8, 0x0002F610)  /* hook des_heap_size: HAVOK's lis, the size recorded */
DES_REGION_ADDR(0x00038FFC, 0x00036B44)  /* hook des_heap_size: LUA's lis, the size it takes */
DES_REGION_ADDR(0x00039044, 0x00036B8C)  /* hook des_heap_size: LUA's lis, its arena's size */
DES_REGION_ADDR(0x000390B0, 0x00036BF8)  /* hook des_heap_size: LUA's lis, the size recorded */
DES_REGION_ADDR(0x00039210, 0x00036D58)  /* hook + call des_luaheap: Lua's heap, alloc */
DES_REGION_ADDR(0x00039540, 0x00037088)  /* hook + call des_luaheap: Lua's heap, block size */
DES_REGION_ADDR(0x00039790, 0x000372D8)  /* hook + call des_luaheap: Lua's heap, realloc */
DES_REGION_ADDR(0x00039870, 0x000373B8)  /* hook + call des_luaheap: Lua's heap, owns block */
DES_REGION_ADDR(0x00039940, 0x00037488)  /* hook + call des_luaheap: Lua's heap, free */
DES_REGION_ADDR(0x00039A10, 0x00037558)  /* hook + call des_luaheap: Lua's heap, alloc */
DES_REGION_ADDR(0x00039AE0, 0x00037628)  /* hook + call des_luaheap: Lua's heap, free */
DES_REGION_ADDR(0x00039BB0, 0x000376F8)  /* hook + call des_luaheap: Lua's heap, realloc */
DES_REGION_ADDR(0x00039D50, 0x00037898)  /* hook + call des_luaheap: Lua's heap, alloc aligned */
DES_REGION_ADDR(0x00039E30, 0x00037978)  /* hook + call des_luaheap: Lua's heap, realloc aligned */
DES_REGION_ADDR(0x00039F20, 0x00037A68)  /* hook + call des_luaheap: Lua's heap, realloc aligned */
DES_REGION_ADDR(0x0003A0D8, 0x00037C20)  /* hook + call des_luaheap: Lua's heap, alloc aligned */
DES_REGION_ADDR(0x0003A1FC, 0x00037D44)  /* hook des_heap_size: DEBUG's lis, the size it takes */
DES_REGION_ADDR(0x0003A244, 0x00037D8C)  /* hook des_heap_size: DEBUG's lis, its arena's size */
DES_REGION_ADDR(0x0003A2B0, 0x00037DF8)  /* hook des_heap_size: DEBUG's lis, the size recorded */
DES_REGION_ADDR(0x0003B3FC, 0x00038F44)  /* hook des_coreres_size: CORERES's lis, the size it takes */
DES_REGION_ADDR(0x0003B444, 0x00038F8C)  /* hook des_coreres_size: CORERES's lis, its arena's size */
DES_REGION_ADDR(0x0003B4B0, 0x00038FF8)  /* hook des_coreres_size: CORERES's lis, the size recorded */
DES_REGION_ADDR(0x0003C5FC, 0x0003A144)  /* hook des_heap_size: FFX's lis, the size it takes */
DES_REGION_ADDR(0x0003C644, 0x0003A18C)  /* hook des_heap_size: FFX's lis, its arena's size */
DES_REGION_ADDR(0x0003C6B0, 0x0003A1F8)  /* hook des_heap_size: FFX's lis, the size recorded */
DES_REGION_ADDR(0x0003C758, 0x0003A2A0)  /* hook + call des_luaheap: Lua's small heap, free */
DES_REGION_ADDR(0x0003C9A8, 0x0003A4F0)  /* hook + call des_luaheap: Lua's small heap, realloc aligned */
DES_REGION_ADDR(0x0003CA98, 0x0003A5E0)  /* hook + call des_luaheap: Lua's small heap, alloc aligned */
DES_REGION_ADDR(0x0003CB78, 0x0003A6C0)  /* hook + call des_luaheap: Lua's small heap, block size */
DES_REGION_ADDR(0x0003CC48, 0x0003A790)  /* hook + call des_luaheap: Lua's small heap, owns block */
DES_REGION_ADDR(0x0003CDF8, 0x0003A940)  /* hook + call des_luaheap: Lua's small heap, realloc aligned */
DES_REGION_ADDR(0x0003CEE8, 0x0003AA30)  /* hook + call des_luaheap: Lua's small heap, alloc aligned */
DES_REGION_ADDR(0x0003D208, 0x0003AD50)  /* hook + call des_luaheap: Lua's small heap, realloc */
DES_REGION_ADDR(0x0003D2E8, 0x0003AE30)  /* hook + call des_luaheap: Lua's small heap, free */
DES_REGION_ADDR(0x0003D478, 0x0003AFC0)  /* hook + call des_luaheap: Lua's small heap, alloc */
DES_REGION_ADDR(0x0003D548, 0x0003B090)  /* hook + call des_luaheap: Lua's small heap, alloc */
DES_REGION_ADDR(0x0003D618, 0x0003B160)  /* hook + call des_luaheap: Lua's small heap, realloc */
DES_REGION_ADDR(0x0003D7FC, 0x0003B344)  /* hook des_heap_size: HGSYS's lis, the size it takes */
DES_REGION_ADDR(0x0003D844, 0x0003B38C)  /* hook des_heap_size: HGSYS's lis, its arena's size */
DES_REGION_ADDR(0x0003D8B0, 0x0003B3F8)  /* hook des_heap_size: HGSYS's lis, the size recorded */
DES_REGION_ADDR(0x0003FBFC, 0x0003D744)  /* hook des_heap_size: MAIN's lis, the size it takes */
DES_REGION_ADDR(0x0003FC44, 0x0003D78C)  /* hook des_heap_size: MAIN's lis, its arena's size */
DES_REGION_ADDR(0x0003FCB0, 0x0003D7F8)  /* hook des_heap_size: MAIN's lis, the size recorded */
DES_REGION_ADDR(0x00041FFC, 0x0003FB44)  /* hook des_heap_size: MENU's lis, the size it takes */
DES_REGION_ADDR(0x00042044, 0x0003FB8C)  /* hook des_heap_size: MENU's lis, its arena's size */
DES_REGION_ADDR(0x000420B0, 0x0003FBF8)  /* hook des_heap_size: MENU's lis, the size recorded */
DES_REGION_ADDR(0x0006C860, 0x0006A180)  /* hook des_coop_hook: the ghost colour upload returned (the material put back) */
DES_REGION_ADDR(0x00080E88, 0x0007E7A8)  /* hook des_coop_hook: the ghost colour upload starting (a player's own glow colour) */
DES_REGION_ADDR(0x000B14C8, 0x000AEDE8)  /* call kSpacingPlay */
DES_REGION_ADDR(0x000B15C8, 0x000AEEE8)  /* call kFontPlay */
DES_REGION_ADDR(0x000D5B24, 0x000D3444)  /* hook des_cam_own */
DES_REGION_ADDR(0x000E9650, 0x000E6F70)  /* hook des_coop_hook: the ghost model draw (a player's own glow colour) */
DES_REGION_ADDR(0x00110608, 0x0010DF28)  /* hook des_mouse_look */
DES_REGION_ADDR(0x001107C0, 0x0010E0E0)  /* hook des_cam_step */
DES_REGION_ADDR(0x00119670, 0x001176D0)  /* hook des_mouse_look */
DES_REGION_ADDR(0x00119818, 0x00117878)  /* hook des_cam_rate */
DES_REGION_ADDR(0x001198D8, 0x00117938)  /* hook des_cam_rate */
DES_REGION_ADDR(0x00119FAC, 0x0011800C)  /* hook des_cam_rate */
DES_REGION_ADDR(0x0011A018, 0x00118078)  /* hook des_cam_rate */
DES_REGION_ADDR(0x0011A100, 0x00118160)  /* hook des_cam_rate */
DES_REGION_ADDR(0x0011B830, 0x00119890)  /* hook des_cam_rate */
DES_REGION_ADDR(0x0011C0E8, 0x0011A148)  /* hook des_cam_rate */
DES_REGION_ADDR(0x0011C15C, 0x0011A1BC)  /* hook des_cam_keep */
DES_REGION_ADDR(0x0011C2BC, 0x0011A31C)  /* hook des_cam_rate */
DES_REGION_ADDR(0x0011C2FC, 0x0011A35C)  /* hook des_mouse_look */
DES_REGION_ADDR(0x0011C758, 0x0011A7B8)  /* hook des_mouse_look */
DES_REGION_ADDR(0x0011C910, 0x0011A970)  /* hook des_mouse_look */
DES_REGION_ADDR(0x0011CF84, 0x0011AFE4)  /* hook des_cam_rate */
DES_REGION_ADDR(0x0011CF98, 0x0011AFF8)  /* hook des_cam_rate */
DES_REGION_ADDR(0x0011D2D4, 0x0011B334)  /* hook des_cam_rate */
DES_REGION_ADDR(0x0011D6E4, 0x0011B744)  /* hook des_cam_rate */
DES_REGION_ADDR(0x0011D820, 0x0011B880)  /* hook des_cam_rate */
DES_REGION_ADDR(0x00123100, 0x00121160)  /* hook des_cam_rate */
DES_REGION_ADDR(0x00123164, 0x001211C4)  /* hook des_cam_rate */
DES_REGION_ADDR(0x00124188, 0x001221E8)  /* hook des_cam_rate */
DES_REGION_ADDR(0x0012554C, 0x001235AC)  /* hook des_cam_rate */
DES_REGION_ADDR(0x001256D4, 0x00123734)  /* hook des_cam_rate */
DES_REGION_ADDR(0x0012B2F8, 0x00129358)  /* call: the debug camera's moves (DbgCamControls) */
DES_REGION_ADDR(0x0012EE08, 0x0012CE68)  /* call, wrapped (des_aspect) */
DES_REGION_ADDR(0x0012F074, 0x0012D0D4)  /* hook des_cam_ctor */
DES_REGION_ADDR(0x0012F0DC, 0x0012D13C)  /* hook des_cam_ctor */
DES_REGION_ADDR(0x0012F19C, 0x0012D1FC)  /* hook des_frustum_tall */
DES_REGION_ADDR(0x001381E8, 0x00136248)  /* call */
DES_REGION_ADDR(0x001427D4, 0x00140834)  /* hook des_area_hook: lwz r29, the save's area */
DES_REGION_ADDR(0x0014422C, 0x0014228C)  /* hook des_dbgmenu_hook: the frame step has the pad device (free camera) */
DES_REGION_ADDR(0x00145E78, 0x00143ED8)  /* hook des_area_hook: cmplwi r0,8, the collision archive */
DES_REGION_ADDR(0x00145E8C, 0x00143EEC)  /* hook des_area_hook: and r9,r0,r9, the collision archive */
DES_REGION_ADDR(0x0015AE10, 0x00158E70)  /* call kLoadSouls */
DES_REGION_ADDR(0x0015C878, 0x0015A8D8)  /* call: the debug title step's constructor */
DES_REGION_ADDR(0x00162D0C, 0x00160D6C)  /* data kGameParamCases */
DES_REGION_ADDR(0x0016F42C, 0x0016D48C)  /* hook des_dbgmenu_hook: cmpwi before the title step's constructor (0x0018B7D0) */
DES_REGION_ADDR(0x0017A4A8, 0x00178508)  /* hook des_coop_hook: the summoned reload's load step */
DES_REGION_ADDR(0x0017B258, 0x001792B8)  /* call */
DES_REGION_ADDR(0x00185204, 0x00183264)  /* code: des_qwc_local, the new-game step's calls of 0x00920FC8 (returns) */
DES_REGION_ADDR(0x001856BC, 0x0018371C)  /* code: des_qwc_local, the new-game step's calls of 0x00920FC8 (returns) */
DES_REGION_ADDR(0x0018574C, 0x001837AC)  /* code: des_qwc_local, the new-game step's calls of 0x00920FC8 (returns) */
DES_REGION_ADDR(0x0018CE48, 0x0018AEA8)  /* hook des_area_hook: cmplwi r0,8, the title's Load Game world test */
DES_REGION_ADDR(0x0018CE50, 0x0018AEB0)  /* hook des_area_hook: lis r0,0x800, the Tutorial fallback */
DES_REGION_ADDR(0x00196158, 0x001941B8)  /* call */
DES_REGION_ADDR(0x001C6760, 0x001C47C0)  /* call: a pad source on again (debug menu) */
DES_REGION_ADDR(0x001C67A8, 0x001C4808)  /* call: a pad source off (debug menu) */
DES_REGION_ADDR(0x001D17A0, 0x001CF800)  /* call */
DES_REGION_ADDR(0x001D1E64, 0x001CFEC4)  /* hook des_phys_rate */
DES_REGION_ADDR(0x001D35D8, 0x001D1638)  /* call */
DES_REGION_ADDR(0x001DF83C, 0x001DD89C)  /* hook des_phys_kf */
DES_REGION_ADDR(0x001E2E00, 0x001E0E60)  /* hook des_rest_gate */
DES_REGION_ADDR(0x001EF6D0, 0x001ED730)  /* hook des_phys_kf */
DES_REGION_ADDR(0x001FEAF4, 0x001FCB54)  /* hook des_slide_rate */
DES_REGION_ADDR(0x001FECA8, 0x001FCD08)  /* hook des_air_rate */
DES_REGION_ADDR(0x001FED50, 0x001FCDB0)  /* hook des_slide_rate */
DES_REGION_ADDR(0x0020D3C0, 0x0020B420)  /* call des_seamless_game (by address): Tutorial_end's */
DES_REGION_ADDR(0x0020E788, 0x0020C7E8)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x0020FB8C, 0x0020DBEC)  /* hook des_coop_hook: the save request 0x0020FB78's gate (a friend's game asked for a save) */
DES_REGION_ADDR(0x0020FBB8, 0x0020DC18)  /* hook des_coop_hook: the save request 0x0020FBA8's gate (the same) */
DES_REGION_ADDR(0x002107B8, 0x0020E818)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x00211544, 0x0020F5A4)  /* code read: the save's build before the character's writer (a friend's own save) */
DES_REGION_ADDR(0x00211548, 0x0020F5A8)  /* hook des_coop_hook: the character's writer in the save's build (a friend's own save has its own form) */
DES_REGION_ADDR(0x0021154C, 0x0020F5AC)  /* code read: the bl to the character's writer (a friend's own save) */
DES_REGION_ADDR(0x00211550, 0x0020F5B0)  /* hook des_coop_hook: after the character's writer (the form back) */
DES_REGION_ADDR(0x002117E8, 0x0020F848)  /* hook des_coop_hook: the save step's gate (a friend's own save) */
DES_REGION_ADDR(0x00217E70, 0x00215ED0)  /* hook des_motion_blur */
DES_REGION_ADDR(0x002184DC, 0x0021653C)  /* hook des_dof */
DES_REGION_ADDR(0x00226778, 0x002247D8)  /* call */
DES_REGION_ADDR(0x0025C5EC, 0x0025A64C)  /* call des_coop_hook: the area items' remove, its taken flag's set (a friend keeps its pickups) */
DES_REGION_ADDR(0x0025CB6C, 0x0025ABCC)  /* hook des_coop_hook: the area items' add after lwz r9,0x8C(r9) (a friend gets the items too) */
DES_REGION_ADDR(0x0025CC34, 0x0025AC94)  /* hook des_coop_hook: the area items' add after bl 0x005087C8 (a friend's own taken flags) */
DES_REGION_ADDR(0x0025EB88, 0x0025CBE8)  /* hook des_fade_rate */
DES_REGION_ADDR(0x0025EC14, 0x0025CC74)  /* hook des_fade_rate */
DES_REGION_ADDR(0x0026558C, 0x002635EC)  /* hook des_fade_rate */
DES_REGION_ADDR(0x00265C88, 0x00263CE8)  /* hook des_fade_rate */
DES_REGION_ADDR(0x0026FB20, 0x0026DB80)  /* hook des_dev_hook */
DES_REGION_ADDR(0x0026FC48, 0x0026DCA8)  /* hook des_dev_hook */
DES_REGION_ADDR(0x0026FC98, 0x0026DCF8)  /* hook des_dev_hook */
DES_REGION_ADDR(0x00272A88, 0x00270AE8)  /* hook des_coop_hook: an enemy's souls, the guest test (a friend's full souls) */
DES_REGION_ADDR(0x00272C28, 0x00270C88)  /* call des_dev (by address): the scripts' kill */
DES_REGION_ADDR(0x00273620, 0x00271680)  /* call */
DES_REGION_ADDR(0x002737A0, 0x00271800)  /* call */
DES_REGION_ADDR(0x00273BE0, 0x00271C40)  /* call */
DES_REGION_ADDR(0x00273D38, 0x00271D98)  /* hook des_move_post */
DES_REGION_ADDR(0x00273D4C, 0x00271DAC)  /* return address in 0x00273D38 */
DES_REGION_ADDR(0x0027882C, 0x0027688C)  /* hook des_dev_hook */
DES_REGION_ADDR(0x002802E0, 0x0027E3E8)  /* call */
DES_REGION_ADDR(0x0028033C, 0x0027E444)  /* hook des_coop_hook: the HP update's base, before its rates (enemy difficulty) */
DES_REGION_ADDR(0x00280724, 0x0027E82C)  /* hook des_dev_hook */
DES_REGION_ADDR(0x00280C78, 0x0027ED80)  /* hook des_dev_hook */
DES_REGION_ADDR(0x00280E64, 0x0027EF6C)  /* hook des_dev_hook */
DES_REGION_ADDR(0x00280F88, 0x0027F090)  /* hook des_dev_hook */
DES_REGION_ADDR(0x002818D0, 0x0027F9D8)  /* hook des_dev_hook */
DES_REGION_ADDR(0x00286614, 0x0028464C)  /* hook des_dev_hook */
DES_REGION_ADDR(0x00286654, 0x0028468C)  /* hook des_stamina_carry */
DES_REGION_ADDR(0x0028B224, 0x0028925C)  /* hook des_dev_hook */
DES_REGION_ADDR(0x0028B228, 0x00289260)  /* hook des_coop_hook: a hit's damage after its calculation (enemy difficulty) */
DES_REGION_ADDR(0x002977C0, 0x002957F8)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x002986B8, 0x002966F0)  /* call */
DES_REGION_ADDR(0x00299B74, 0x00297BAC)  /* hook des_coop_hook: an NPC's setup after lbz r0,0xE8(r9) (a friend notes the NPCs it sets up as the host's) */
DES_REGION_ADDR(0x00299BB0, 0x00297BE8)  /* hook des_coop_hook: an NPC's setup after mr r23,r3, its new character (the same) */
DES_REGION_ADDR(0x0029EC08, 0x0029CC40)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x002A6AA8, 0x002A4AE0)  /* wrapped kChrInsThread */
DES_REGION_ADDR(0x002A6AF4, 0x002A4B2C)  /* return address in 0x002A6AA8 */
DES_REGION_ADDR(0x002A6B14, 0x002A4B4C)  /* return address in 0x002A6AA8 */
DES_REGION_ADDR(0x002A6B24, 0x002A4B5C)  /* return address in 0x002A6AA8 */
DES_REGION_ADDR(0x002A6B34, 0x002A4B6C)  /* return address in 0x002A6AA8 */
DES_REGION_ADDR(0x002A6B50, 0x002A4B88)  /* return address in 0x002A6AA8 */
DES_REGION_ADDR(0x002A6B60, 0x002A4B98)  /* return address in 0x002A6AA8 */
DES_REGION_ADDR(0x002A6B7C, 0x002A4BB4)  /* return address in 0x002A6AA8 */
DES_REGION_ADDR(0x002A6B98, 0x002A4BD0)  /* return address in 0x002A6AA8 */
DES_REGION_ADDR(0x002A6BA0, 0x002A4BD8)  /* return address in 0x002A6AA8 */
DES_REGION_ADDR(0x002A6BB0, 0x002A4BE8)  /* return address in 0x002A6AA8 */
DES_REGION_ADDR(0x002A6BD0, 0x002A4C08)  /* return address in 0x002A6AA8 */
DES_REGION_ADDR(0x002A6BEC, 0x002A4C24)  /* return address in 0x002A6AA8 */
DES_REGION_ADDR(0x002A6BF8, 0x002A4C30)  /* return address in 0x002A6AA8 */
DES_REGION_ADDR(0x002A6C34, 0x002A4C6C)  /* return address in 0x002A6AA8 */
DES_REGION_ADDR(0x002A6C58, 0x002A4C90)  /* return address in 0x002A6AA8 */
DES_REGION_ADDR(0x002A6C60, 0x002A4C98)  /* return address in 0x002A6AA8 */
DES_REGION_ADDR(0x002A6C70, 0x002A4CA8)  /* return address in 0x002A6AA8 */
DES_REGION_ADDR(0x002A6CA8, 0x002A4CE0)  /* return address in 0x002A6AA8 */
DES_REGION_ADDR(0x002B2984, 0x002B09BC)  /* hook des_coop_hook: a corpse's drop add after lwz r9,0x8C(r9) (a friend gets drops too) */
DES_REGION_ADDR(0x002BA760, 0x002B8798)  /* call des_chr_types: a character type asked whether its files have loaded */
DES_REGION_ADDR(0x002BE118, 0x002BC150)  /* hook des_chr_types_hook: cmpwi cr7,r0,0, a character type slot's test */
DES_REGION_ADDR(0x002BE174, 0x002BC1AC)  /* hook des_limit_hook: li r31,-1, no character type slot */
DES_REGION_ADDR(0x002BE380, 0x002BC3B8)  /* hook des_chr_types_hook: bne cr7, the walk over the character types is over */
DES_REGION_ADDR(0x002BE430, 0x002BC468)  /* hook des_chr_types_hook: bdnz, the character type manager's slots are empty */
DES_REGION_ADDR(0x002BE4E4, 0x002BC51C)  /* hook des_chr_types_hook: cmpwi cr7,r28,0, a character type taken out */
DES_REGION_ADDR(0x002C2848, 0x002C0880)  /* hook des_coop_hook: the constructor of an NPC with a model of its own, the look a visitor's game gives it (a friend keeps the one a body's game gives) */
DES_REGION_ADDR(0x002C32D8, 0x002C1310)  /* hook des_coop_hook: the same in its twin */
DES_REGION_ADDR(0x002C9600, 0x002C7638)  /* hook des_coop_hook: message 0x26's read (an area character's place, from the host), held after a load */
DES_REGION_ADDR(0x002C96A8, 0x002C76E0)  /* hook des_coop_hook: message 0x26's read in its loop (the same) */
DES_REGION_ADDR(0x002C9740, 0x002C7778)  /* hook des_coop_hook: message 4's read (the area characters' states, from the host), held after a load */
DES_REGION_ADDR(0x002C98C4, 0x002C78FC)  /* hook des_coop_hook: message 0x21's read (the area characters' states, from a member), held after a load */
DES_REGION_ADDR(0x002C9AEC, 0x002C7B24)  /* hook des_coop_hook: message 3's read (the area characters' places, from a member), held after a load */
DES_REGION_ADDR(0x002CA45C, 0x002C8494)  /* hook des_coop_hook: the owned-list lookup's end (whether a character is this game's own) */
DES_REGION_ADDR(0x002CB178, 0x002C91B0)  /* hook des_coop_hook: the area sync object's set-up for a new area */
DES_REGION_ADDR(0x002CE440, 0x002CC478)  /* hook des_coop_hook: the area's update, after its send of message 0x21 */
DES_REGION_ADDR(0x002CE90C, 0x002CC944)  /* hook des_coop_hook: the host's share-out of the area's characters */
DES_REGION_ADDR(0x002D0EB0, 0x002CF2D8)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x002D8978, 0x002D7140)  /* call */
DES_REGION_ADDR(0x002DD368, 0x002DC058)  /* call kUseGoods */
DES_REGION_ADDR(0x002DDAA8, 0x002DC798)  /* hook des_coop_hook: a character's draw update (a friend's own phantom glow) */
DES_REGION_ADDR(0x002DDADC, 0x002DC7CC)  /* hook des_coop_hook: a character's draw update, the material kind's type read (a friend draws an NPC of type 4 as the host does) */
DES_REGION_ADDR(0x002DDB48, 0x002DC838)  /* hook des_coop_hook: a character's draw update, the draw path's type read (a friend draws an NPC of type 4 as the host does) */
DES_REGION_ADDR(0x002DDB90, 0x002DC880)  /* hook des_coop_hook: a character's draw update, 0x0025D418's type read (a friend draws an NPC of type 4 as the host does) */
DES_REGION_ADDR(0x002E09E4, 0x002DDDA4)  /* hook des_coop_hook: a character's model update, the phantom draw path's check for type 4 (a friend's NPCs of type 4 drawn as the host draws them) */
DES_REGION_ADDR(0x002E0A2C, 0x002DDDEC)  /* hook des_coop_hook: a character's model update, 0x0025D418's type read (a friend's NPCs of type 4 drawn as the host draws them) */
DES_REGION_ADDR(0x002E0BDC, 0x002DDF9C)  /* hook des_coop_hook: a character's main draw object made, the phantom draw path's check for type 4 (a friend's NPCs of type 4 made as the host makes them) */
DES_REGION_ADDR(0x002E0C20, 0x002DDFE0)  /* hook des_coop_hook: a character's main draw object made, 0x0025D418's type read (a friend's NPCs of type 4 made as the host makes them) */
DES_REGION_ADDR(0x002E0EE0, 0x002DE2A0)  /* hook des_coop_hook: a character's draw objects' build, the phantom draw path's check for type 4 (a friend's NPCs of type 4 built as the host builds them) */
DES_REGION_ADDR(0x002E0F28, 0x002DE2E8)  /* hook des_coop_hook: a character's draw objects' build, 0x0025D418's type read (a friend's NPCs of type 4 built as the host builds them) */
DES_REGION_ADDR(0x002E1000, 0x002DE3C0)  /* hook des_coop_hook: a character's draw objects' build, the face's type read (a friend's NPCs of type 4 get their faces) */
DES_REGION_ADDR(0x002EC2B8, 0x002EA2B0)  /* call */
DES_REGION_ADDR(0x002EDEB0, 0x002EBEA8)  /* hook des_dev_hook */
DES_REGION_ADDR(0x002F5B14, 0x002F3B0C)  /* hook des_ik_rate */
DES_REGION_ADDR(0x002F5CCC, 0x002F3CC4)  /* hook des_ik_rate */
DES_REGION_ADDR(0x002F5DB8, 0x002F3DB0)  /* hook des_ik_rate */
DES_REGION_ADDR(0x002FF8F0, 0x002FD8E8)  /* hook des_roll_dir */
DES_REGION_ADDR(0x00300BAC, 0x002FEBA4)  /* hook des_kick */
DES_REGION_ADDR(0x00301C24, 0x002FFC1C)  /* hook des_roll_dir */
DES_REGION_ADDR(0x0030C2DC, 0x0030A2D4)  /* hook des_net_sync */
DES_REGION_ADDR(0x0030C330, 0x0030A328)  /* hook des_net_sync */
DES_REGION_ADDR(0x0030C378, 0x0030A370)  /* hook des_net_sync */
DES_REGION_ADDR(0x0030C46C, 0x0030A464)  /* hook des_net_sync */
DES_REGION_ADDR(0x0030F2BC, 0x0030D2B4)  /* hook des_roll_tie */
DES_REGION_ADDR(0x0030F734, 0x0030D72C)  /* hook des_roll_dir */
DES_REGION_ADDR(0x00310AA8, 0x0030EAA0)  /* hook des_kick */
DES_REGION_ADDR(0x00313B24, 0x00311B1C)  /* hook des_net_sync */
DES_REGION_ADDR(0x003147EC, 0x003127E4)  /* hook des_ghost_rate */
DES_REGION_ADDR(0x00314ABC, 0x00312AB4)  /* hook des_ghost_rate */
DES_REGION_ADDR(0x00315030, 0x00313028)  /* hook des_ghost_rate */
DES_REGION_ADDR(0x0034E588, 0x0034C878)  /* hook des_area_hook: cmplwi r11,5, the talk scripts */
DES_REGION_ADDR(0x0037A3A0, 0x00378690)  /* hook des_coop_hook: an effect's target test, the souls' byte (a friend in body form gets no soul-only effect) */
DES_REGION_ADDR(0x0037CA58, 0x0037AD48)  /* call */
DES_REGION_ADDR(0x00391818, 0x0038FB08)  /* hook des_net_replay */
DES_REGION_ADDR(0x003957B8, 0x00393AA8)  /* hook des_net_replay */
DES_REGION_ADDR(0x003A596C, 0x003A3C5C)  /* hook des_net_replay */
DES_REGION_ADDR(0x003A5CA8, 0x003A3F98)  /* hook des_net_show */
DES_REGION_ADDR(0x003A5EA0, 0x003A4190)  /* hook des_net_replay */
DES_REGION_ADDR(0x003D42BC, 0x003D25AC)  /* hook des_twist_rate */
DES_REGION_ADDR(0x003D8520, 0x003D6810)  /* call des_sound_banks: a loaded bank by name */
DES_REGION_ADDR(0x003D8968, 0x003D6C58)  /* call des_sound_banks: a bank's release */
DES_REGION_ADDR(0x003D8B40, 0x003D6E30)  /* call des_sound_banks: a bank's load (name, bank set) */
DES_REGION_ADDR(0x003DBA18, 0x003D9D08)  /* call */
DES_REGION_ADDR(0x003DBBB0, 0x003D9EA0)  /* call */
DES_REGION_ADDR(0x003DDE08, 0x003DC0F8)  /* hook des_area_hook: extsw r5,r5, ds_se_m%02d released */
DES_REGION_ADDR(0x003DDE5C, 0x003DC14C)  /* hook des_area_hook: extsw r5,r5, ds_bgm_m%02d released */
DES_REGION_ADDR(0x003DDFF4, 0x003DC2E4)  /* hook des_area_hook: extsw r29,r28, ds_se_m%02d loaded */
DES_REGION_ADDR(0x003DE04C, 0x003DC33C)  /* hook des_area_hook: mr r5,r29, ds_bgm_m%02d loaded */
DES_REGION_ADDR(0x003DE9C8, 0x003DCCB8)  /* hook des_sound_bank_hook: cmplwi r0,8998, a sound bank's release */
DES_REGION_ADDR(0x003DEC20, 0x003DCF10)  /* hook des_sound_bank_hook: lwz r3,0x14(r31), the sound module's teardown */
DES_REGION_ADDR(0x003DEF18, 0x003DD208)  /* hook des_sound_bank_hook: lwz r3,0x14(r31), its other teardown */
DES_REGION_ADDR(0x003DF134, 0x003DD424)  /* hook des_limit_hook: cmplwi r0,8998, a sound bank ID */
DES_REGION_ADDR(0x003DF2DC, 0x003DD5CC)  /* hook des_limit_hook: cmpwi r27,0, no sound bank slot */
DES_REGION_ADDR(0x003E2DF0, 0x003E10E0)  /* hook des_sun_gate */
DES_REGION_ADDR(0x003E6330, 0x003E4620)  /* hook des_sun_gate */
DES_REGION_ADDR(0x003E6518, 0x003E4808)  /* hook des_sun_gate */
DES_REGION_ADDR(0x00400190, 0x003FE480)  /* call: DbgMenuPad, this frame's keys */
DES_REGION_ADDR(0x004008A0, 0x003FEB90)  /* call: DbgMenuHgDraw, the timer */
DES_REGION_ADDR(0x00400F30, 0x003FF220)  /* call: DbgMenuHgDraw, the update */
DES_REGION_ADDR(0x00401C60, 0x003FFF50)  /* call: DbgMenuHgDraw, the window */
DES_REGION_ADDR(0x00406F08, 0x004051F8)  /* call: a debug menu label node */
DES_REGION_ADDR(0x004117E4, 0x0040FAD4)  /* hook des_coop_hook: after RecvGlobalQwc's online blend (a friend plays in the host's world tendency) */
DES_REGION_ADDR(0x00411958, 0x0040FC48)  /* hook des_coop_hook: the scripts' SaveRequest, past its first check (a friend's script asked for a save) */
DES_REGION_ADDR(0x004119E0, 0x0040FCD0)  /* hook des_coop_hook: the same in SaveRequest_Profile */
DES_REGION_ADDR(0x00419670, 0x00417960)  /* call des_seamless_game (by address): the own bloodstain shown (ParamInitialize's type 0 path) */
DES_REGION_ADDR(0x00419DCC, 0x004180BC)  /* hook des_coop_hook: after a load's world swap of the flags (a guest's own world kept) */
DES_REGION_ADDR(0x00439358, 0x00437648)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x0043E4E0, 0x0043C7D0)  /* hook + call des_coop_hook, des_seamless_game: SetTextEffect (a friend's revival after its "The Demon Was Destroyed") */
DES_REGION_ADDR(0x0043EDE0, 0x0043D0D0)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x004418B8, 0x0043FBA8)  /* call */
DES_REGION_ADDR(0x00441AB8, 0x0043FDA8)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x00443838, 0x00441B28)  /* call */
DES_REGION_ADDR(0x00445F30, 0x00444220)  /* call des_seamless_game (by address): SetChrType */
DES_REGION_ADDR(0x00446C68, 0x00444F58)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x00447258, 0x00445548)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x00447EA0, 0x00446190)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x0044A368, 0x00448658)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x0044A5E4, 0x004488D4)  /* hook des_coop_hook: SetClearBonus, the session's member count (everyone's full boss souls) */
DES_REGION_ADDR(0x0044C6F0, 0x0044A9E0)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x0044C780, 0x0044AA70)  /* hook des_coop_hook: the end of WarpNextStageKick (a guest going home loads its own area) */
DES_REGION_ADDR(0x00451430, 0x0044F720)  /* call */
DES_REGION_ADDR(0x00467628, 0x00465918)  /* hook des_coop_hook: a script event's name */
DES_REGION_ADDR(0x004C9638, 0x004C7928)  /* hook des_coop_hook: the talk check after bl 0x0026F378 (a friend can talk to the NPCs) */
DES_REGION_ADDR(0x004C9C5C, 0x004C7F4C)  /* hook des_coop_hook: the talk check after bl 0x0026F378 (a friend can talk to the NPCs) */
DES_REGION_ADDR(0x005086F8, 0x005069E8)  /* hook des_coop_hook: the event flags' set (progress kept for every player) */
DES_REGION_ADDR(0x00508820, 0x00506B10)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x00508C00, 0x00506EF0)  /* hook des_coop_hook: a guest's join fills its flag copies (its own world's flags kept) */
DES_REGION_ADDR(0x00509678, 0x00507968)  /* hook des_coop_hook: the flags' writer (a friend's own save writes its own world's flags) */
DES_REGION_ADDR(0x0051574C, 0x00513A3C)  /* hook des_area_hook: mr r31,r3, the world whose effects bank loads */
DES_REGION_ADDR(0x005157F8, 0x00513AE8)  /* hook des_area_hook: cmplwi r31,8, the effects bank */
DES_REGION_ADDR(0x00515810, 0x00513B00)  /* hook des_area_hook: and r9,r0,r9, the effects bank */
DES_REGION_ADDR(0x0052C2D8, 0x0052A5F8)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x00532108, 0x005303E8)  /* call des_seamless_game (by address): a member's P2P message read */
DES_REGION_ADDR(0x00532358, 0x00530638)  /* call des_seamless_game (by address): the host's P2P message read */
DES_REGION_ADDR(0x0053B31C, 0x005395FC)  /* hook des_coop_hook: the session's leave */
DES_REGION_ADDR(0x0053C1F8, 0x0053A4D8)  /* hook des_coop_hook: the network code's leave (OnIrregularLeaveSession), logged */
DES_REGION_ADDR(0x0053C208, 0x0053A4E8)  /* hook des_net_script: the session's send to everyone */
DES_REGION_ADDR(0x0053C66C, 0x0053A94C)  /* hook des_coop_hook: the send's leave, more than 1000 messages waiting, logged */
DES_REGION_ADDR(0x0053CFE8, 0x0053B2C8)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x0053E368, 0x0053C648)  /* hook des_coop_hook: the session event dispatch's member-left case (a leave during a load taken at once) */
DES_REGION_ADDR(0x0053EA2C, 0x0053CD0C)  /* hook des_coop_hook: the session's check of a joined guest (a friend joins in either form) */
DES_REGION_ADDR(0x0053EDAC, 0x0053D08C)  /* hook des_coop_hook: the session update's leave, network memory under 64 KB, logged */
DES_REGION_ADDR(0x00540A24, 0x0053ED04)  /* hook des_coop_hook: the send's leave, more than 1000 messages waiting, logged */
DES_REGION_ADDR(0x00540D90, 0x0053F070)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x00541B78, 0x0053FE58)  /* call des_seamless_game (by address): a connection's P2P message read */
DES_REGION_ADDR(0x0054E8C0, 0x005507F8)  /* hook des_net_show */
DES_REGION_ADDR(0x0054E8F8, 0x00550830)  /* hook des_net_show */
DES_REGION_ADDR(0x0054E934, 0x0055086C)  /* hook des_net_grade_poll */
DES_REGION_ADDR(0x00558884, 0x005595A4)  /* hook des_net_show */
DES_REGION_ADDR(0x00560904, 0x00561624)  /* hook des_net_show */
DES_REGION_ADDR(0x00562BC4, 0x005638E4)  /* hook des_net_show */
DES_REGION_ADDR(0x00567E9C, 0x00568BBC)  /* hook des_qwc_local */
DES_REGION_ADDR(0x00595B80, 0x00596DA0)  /* call */
DES_REGION_ADDR(0x00597108, 0x00598328)  /* call */
DES_REGION_ADDR(0x00597388, 0x005985A8)  /* call */
DES_REGION_ADDR(0x0059E3A8, 0x0059F5C8)  /* call */
DES_REGION_ADDR(0x005A5920, 0x005A6B40)  /* call */
DES_REGION_ADDR(0x005C2810, 0x005C3A30)  /* call */
DES_REGION_ADDR(0x005C2848, 0x005C3A68)  /* call */
DES_REGION_ADDR(0x005E31F0, 0x005E4410)  /* call des_point_lights: a light of the point light pool made (its constructor) */
DES_REGION_ADDR(0x005E3C6C, 0x005E4E8C)  /* hook des_point_lights_hook: cmplwi r4,511, a point light updated */
DES_REGION_ADDR(0x005E3CCC, 0x005E4EEC)  /* hook des_limit_hook: cmpwi r0,511, point lights */
DES_REGION_ADDR(0x005E3DD4, 0x005E4FF4)  /* hook des_point_lights_hook: stw r0,0x6414(r27), the point light pool made */
DES_REGION_ADDR(0x005E3EB4, 0x005E50D4)  /* hook des_limit_hook: cmpwi r0,511, point lights */
DES_REGION_ADDR(0x005E3F60, 0x005E5180)  /* hook des_point_lights_hook: cmplwi r4,511, a point light's drawing object */
DES_REGION_ADDR(0x005E3F90, 0x005E51B0)  /* hook des_point_lights_hook: cmplwi r4,511, a point light taken out */
DES_REGION_ADDR(0x005E40DC, 0x005E52FC)  /* hook des_limit_hook: cmpwi r0,511, point lights (the third kind) */
DES_REGION_ADDR(0x005E423C, 0x005E545C)  /* hook des_point_lights_hook: stw r0,0x6414(r27), the point light pool made (other constructor) */
DES_REGION_ADDR(0x005E431C, 0x005E553C)  /* hook des_point_lights_hook: lwz r3,0x6414(r3), the point light pool goes */
DES_REGION_ADDR(0x005E440C, 0x005E562C)  /* hook des_point_lights_hook: lwz r3,0x6414(r3), the point light pool goes (another destructor) */
DES_REGION_ADDR(0x005E4500, 0x005E5720)  /* hook des_point_lights_hook: lwz r3,0x6414(r3), the point light pool goes (the deleting destructor) */
DES_REGION_ADDR(0x005F7254, 0x005F8474)  /* hook des_cut_cam */
DES_REGION_ADDR(0x005F72EC, 0x005F850C)  /* hook des_cut_cam */
DES_REGION_ADDR(0x005F7394, 0x005F85B4)  /* hook des_cut_cam */
DES_REGION_ADDR(0x005F743C, 0x005F865C)  /* hook des_cut_cam */
DES_REGION_ADDR(0x00606538, 0x00607758)  /* hook des_coop_hook: a cutscene's copy, its draw object's draw path, the check for type 4 (a friend draws an NPC of type 4 as the host does) */
DES_REGION_ADDR(0x0060657C, 0x0060779C)  /* hook des_coop_hook: a cutscene's copy, its draw object's draw path, 0x0025D418's type read (a friend draws an NPC of type 4 as the host does) */
DES_REGION_ADDR(0x00608F04, 0x0060A124)  /* hook des_coop_hook: a cutscene's copy of a character set up, the +0x6C draw object's phantom material (0x000DC6E0) (a friend draws an NPC of type 4 as the host does) */
DES_REGION_ADDR(0x00608F38, 0x0060A158)  /* hook des_coop_hook: a cutscene's copy of a character set up, the +0x6C draw object's material kind (0x000DC9C8) (a friend draws an NPC of type 4 as the host does) */
DES_REGION_ADDR(0x00609020, 0x0060A240)  /* hook des_coop_hook: a cutscene's copy of a character set up, the draw path's check for type 4 (a friend draws an NPC of type 4 as the host does) */
DES_REGION_ADDR(0x00609068, 0x0060A288)  /* hook des_coop_hook: a cutscene's copy of a character set up, 0x0025D418's type read (a friend draws an NPC of type 4 as the host does) */
DES_REGION_ADDR(0x00609338, 0x0060A558)  /* hook des_coop_hook: a cutscene's copy of a character set up (its glow and colour) */
DES_REGION_ADDR(0x0060936C, 0x0060A58C)  /* hook des_coop_hook: a cutscene's copy of a character set up, the +0x70 draw object's material kind (0x000D81D0) (a friend draws an NPC of type 4 as the host does) */
DES_REGION_ADDR(0x00609828, 0x0060AA48)  /* hook des_coop_hook: a cutscene's copy, its model made, the check for type 4 (a friend draws an NPC of type 4 as the host does) */
DES_REGION_ADDR(0x0060986C, 0x0060AA8C)  /* hook des_coop_hook: a cutscene's copy, its model made, 0x0025D418's type read (a friend draws an NPC of type 4 as the host does) */
DES_REGION_ADDR(0x006A2E8C, 0x006A3F74)  /* hook des_noise_rate */
DES_REGION_ADDR(0x006A3990, 0x006A4A78)  /* hook des_noise_rate */
DES_REGION_ADDR(0x00718D84, 0x00719E6C)  /* hook des_hud_canvas */
DES_REGION_ADDR(0x0071A6B8, 0x0071B7A0)  /* call kDlgBaseUpdate */
DES_REGION_ADDR(0x0071B5A0, 0x0071C688)  /* call kFontSpacing */
DES_REGION_ADDR(0x0071B728, 0x0071C810)  /* call kFontBegin */
DES_REGION_ADDR(0x00720F20, 0x00722008)  /* code kGetMenuVarFn */
DES_REGION_ADDR(0x00720F50, 0x00722038)  /* call */
DES_REGION_ADDR(0x00720F80, 0x00722068)  /* call */
DES_REGION_ADDR(0x007212A8, 0x00722390)  /* call */
DES_REGION_ADDR(0x00721490, 0x00722578)  /* call */
DES_REGION_ADDR(0x007216D0, 0x007227B8)  /* call */
DES_REGION_ADDR(0x007216F0, 0x007227D8)  /* call */
DES_REGION_ADDR(0x00723450, 0x00724538)  /* call */
DES_REGION_ADDR(0x00723498, 0x00724580)  /* call */
DES_REGION_ADDR(0x007234E0, 0x007245C8)  /* code kPageSwitchFn */
DES_REGION_ADDR(0x00724AD0, 0x00725BB8)  /* call */
DES_REGION_ADDR(0x00724E40, 0x00725F28)  /* hook des_menu_tick */
DES_REGION_ADDR(0x0072D970, 0x0072EA58)  /* call */
DES_REGION_ADDR(0x00736BB0, 0x00737C98)  /* code kEquipCloseFn */
DES_REGION_ADDR(0x007731F0, 0x007742D8)  /* call */
DES_REGION_ADDR(0x00776C98, 0x00777DA8)  /* code kGroupNoHookFn */
DES_REGION_ADDR(0x00776F68, 0x00778078)  /* code kGroupPlaceFn */
DES_REGION_ADDR(0x00777C90, 0x00778DA0)  /* code kGroupInputFn */
DES_REGION_ADDR(0x00778AB8, 0x00779BC8)  /* code kMenuBusyFn */
DES_REGION_ADDR(0x007814F0, 0x00782600)  /* code kListPlaceFn */
DES_REGION_ADDR(0x00789BC0, 0x0078ACD0)  /* call kGaugeUpdate */
DES_REGION_ADDR(0x0078E2E8, 0x0078F3F8)  /* call kSmoothGaugeUpdate */
DES_REGION_ADDR(0x0078EB60, 0x0078FC70)  /* call kGaugeDraw */
DES_REGION_ADDR(0x0078EDC8, 0x0078FED8)  /* call kGaugeDraw */
DES_REGION_ADDR(0x0078F020, 0x00790130)  /* call kGaugeDraw */
DES_REGION_ADDR(0x00798CD8, 0x00799DE8)  /* call kScrollMsgUpdate */
DES_REGION_ADDR(0x0079EF7C, 0x007A008C)  /* hook des_hud_w2s */
DES_REGION_ADDR(0x007A6264, 0x007A7374)  /* hook des_hud_onscreen */
DES_REGION_ADDR(0x007A8C60, 0x007A9D70)  /* call kGetSoulUpdate */
DES_REGION_ADDR(0x007ADB80, 0x007AEC90)  /* call kShortcutUpdate */
DES_REGION_ADDR(0x007B5AE8, 0x007B6BF8)  /* hook des_hud_onscreen */
DES_REGION_ADDR(0x007B61D4, 0x007B72E4)  /* hook des_hud_onscreen */
DES_REGION_ADDR(0x007C8260, 0x007C9370)  /* code kOptionCloseFn */
DES_REGION_ADDR(0x007CA320, 0x007CB430)  /* code kOptionPlaceFn */
DES_REGION_ADDR(0x007CA7E0, 0x007CB8F0)  /* code kOptionRightFn */
DES_REGION_ADDR(0x007CAA70, 0x007CBB80)  /* code kOptionRowFn */
DES_REGION_ADDR(0x007CC598, 0x007CD6A8)  /* code kOptionUpFn */
DES_REGION_ADDR(0x007DC7A0, 0x007DD8B0)  /* call */
DES_REGION_ADDR(0x007E4248, 0x007E5358)  /* call */
DES_REGION_ADDR(0x0081E110, 0x0081F220)  /* call kCmdChoice */
DES_REGION_ADDR(0x0081FA40, 0x00820B50)  /* code kInvCloseFn */
DES_REGION_ADDR(0x00820DD0, 0x00821EE0)  /* code kInvCategoryFn */
DES_REGION_ADDR(0x008219E0, 0x00822AF0)  /* call kInvMessage */
DES_REGION_ADDR(0x0082A440, 0x0082B550)  /* code kStatusCloseFn */
DES_REGION_ADDR(0x00835E10, 0x00836F20)  /* code kDepositCategoryFn */
DES_REGION_ADDR(0x00839748, 0x0083A858)  /* code kTakeCategoryFn */
DES_REGION_ADDR(0x00841A90, 0x00842BA0)  /* code kWorldCloseFn */
DES_REGION_ADDR(0x008725F8, 0x00873708)  /* code kShopCategoryFn */
DES_REGION_ADDR(0x00877980, 0x00878A90)  /* code kRepairCategoryFn */
DES_REGION_ADDR(0x008ABD18, 0x008ACE28)  /* code kSystemCloseFn */
DES_REGION_ADDR(0x008AEB68, 0x008AFC78)  /* hook des_hud_onscreen */
DES_REGION_ADDR(0x008CD078, 0x008CE188)  /* call kNowLoadingUpdate */
DES_REGION_ADDR(0x008DA0E0, 0x008DB1F0)  /* hook des_viewer_rate */
DES_REGION_ADDR(0x008DB170, 0x008DC280)  /* hook des_viewer_rate */
DES_REGION_ADDR(0x008EF430, 0x008F0308)  /* call kLogoUpdate */
DES_REGION_ADDR(0x008F2A58, 0x008F3EA8)  /* call kBackPlateUpdate */
DES_REGION_ADDR(0x008FB4F0, 0x008FC940)  /* call */
DES_REGION_ADDR(0x008FD2A8, 0x008FE6F8)  /* call */
DES_REGION_ADDR(0x009052D8, 0x00906728)  /* call kSpellStepFn */
DES_REGION_ADDR(0x0090FCD0, 0x00911120)  /* call */
DES_REGION_ADDR(0x009E0148, 0x009E1598)  /* call */
DES_REGION_ADDR(0x00A34C48, 0x00A36098)  /* call des_sound_banks: the module's heap check */
DES_REGION_ADDR(0x00A36220, 0x00A37670)  /* call */
DES_REGION_ADDR(0x00A6B2F8, 0x00A6C748)  /* hook des_coop_hook: the game's Lua reader (scripts edited for co-op) */
DES_REGION_ADDR(0x00A7CC60, 0x00A7E0B0)  /* hook + call des_luaheap: a new Lua state */
DES_REGION_ADDR(0x00A8B580, 0x00A8C9D0)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x00A8B770, 0x00A8CBC0)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x00A8B9D0, 0x00A8CE20)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x00A8BCE0, 0x00A8D130)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x00A8BEA8, 0x00A8D2F8)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x00A8CA48, 0x00A8DE98)  /* call */
DES_REGION_ADDR(0x00A8CBF0, 0x00A8E040)  /* call */
DES_REGION_ADDR(0x00A941F8, 0x00A95648)  /* call */
DES_REGION_ADDR(0x00A9DD58, 0x00A9F1A8)  /* hook des_game_error */
DES_REGION_ADDR(0x00AC8078, 0x00AC94C8)  /* boot patch (apply_boot_patches.py) */
DES_REGION_ADDR(0x00B39FD0, 0x00B3B420)  /* call des_sound_banks: the sound module's heap */
DES_REGION_ADDR(0x00B495B8, 0x00B4AA08)  /* call */
DES_REGION_ADDR(0x00B5CFA0, 0x00B5E3F0)  /* call */
DES_REGION_ADDR(0x00B5D2F8, 0x00B5E748)  /* call */
DES_REGION_ADDR(0x00B5D548, 0x00B5E998)  /* call */
DES_REGION_ADDR(0x00CA15A8, 0x00CA29F8)  /* hook des_coop_hook: Lua's string reader (scripts edited for co-op) */
DES_REGION_ADDR(0x00CBA408, 0x00CBB858)  /* code kLuaMemoryThrow */
DES_REGION_ADDR(0x00CD4854, 0x00CD5CA4)  /* hook des_hud_ctx */
DES_REGION_ADDR(0x00D229A4, 0x00D23DF4)  /* hook des_viewport_room */
DES_REGION_ADDR(0x00D67F80, 0x00D693D0)  /* call */
DES_REGION_ADDR(0x00D68218, 0x00D69668)  /* call */
DES_REGION_ADDR(0x00DFE110, 0x00DFF560)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x00DFE2F0, 0x00DFF740)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x00DFE768, 0x00DFFBB8)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x00DFE9F8, 0x00DFFE48)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x00DFF0D0, 0x00E00520)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x00E00D10, 0x00E02160)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x00E2A098, 0x00E2B4E8)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x00E2A9D8, 0x00E2BE28)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x00E2B0B8, 0x00E2C508)  /* call des_seamless_game (by address) */
DES_REGION_ADDR(0x00F60BD0, 0x00F61F90)  /* call kDialogDraw */
DES_REGION_ADDR(0x00F62E68, 0x00F64228)  /* call */
DES_REGION_ADDR(0x00FF54D4, 0x00FF6894)  /* hook des_ik_rate */
DES_REGION_ADDR(0x00FF5680, 0x00FF6A40)  /* hook des_ik_rate */
DES_REGION_ADDR(0x00FF58CC, 0x00FF6C8C)  /* hook des_ik_rate */
DES_REGION_ADDR(0x00FFDFF8, 0x00FFF3B8)  /* hook des_refpose_rate */
DES_REGION_ADDR(0x00FFEA68, 0x00FFFE28)  /* hook des_refpose_rate */
DES_REGION_ADDR(0x00FFFFE4, 0x010013A4)  /* hook des_refpose_rate */
DES_REGION_ADDR(0x0100191C, 0x01002CDC)  /* hook des_refpose_rate */
DES_REGION_ADDR(0x01005978, 0x01006D38)  /* hook des_refpose_rate */
DES_REGION_ADDR(0x0109F2C4, 0x010A0684)  /* hook des_body_xform */
DES_REGION_ADDR(0x011B1D6C, 0x011B312C)  /* hook des_body_sampled */
DES_REGION_ADDR(0x012D86C4, 0x012D9A84)  /* hook des_rag_pose_a */
DES_REGION_ADDR(0x012D9354, 0x012DA714)  /* hook des_rag_pose_b */
DES_REGION_ADDR(0x013B75A8, 0x013B8968)  /* hook des_fx_state */
DES_REGION_ADDR(0x013B75D4, 0x013B8994)  /* hook des_fx_state */
DES_REGION_ADDR(0x013B7940, 0x013B8D00)  /* hook des_fx_state */
DES_REGION_ADDR(0x013B7B9C, 0x013B8F5C)  /* hook des_fx_state */
DES_REGION_ADDR(0x013B7CA4, 0x013B9064)  /* hook des_fx_state */
DES_REGION_ADDR(0x013B7CCC, 0x013B908C)  /* hook des_fx_state */
DES_REGION_ADDR(0x01610188, 0x01611548)  /* hook + call des_luaheap: a new Lua state (second TOC) */
DES_REGION_ADDR(0x0167AC58, 0x0167C018)  /* hook ds_free */
DES_REGION_ADDR(0x0167AC88, 0x0167C048)  /* hook ds_malloc */
DES_REGION_ADDR(0x016DB456, 0x016DC2C6)  /* data des_mods_sound: CueMaxNum's value */
DES_REGION_ADDR(0x016DB46B, 0x016DC2DB)  /* data des_mods_sound: BankSetMaxNum's value */
DES_REGION_ADDR(0x016DB491, 0x016DC301)  /* data des_mods_sound: EmitterMaxNum's value */
DES_REGION_ADDR(0x016EBB98, 0x016ED030)  /* data kNoName */
DES_REGION_ADDR(0x01705B38, 0x01706FE8)  /* data: the debug menu's root text */
DES_REGION_ADDR(0x0185A8B8, 0x0185A8B8)  /* data kEquipVt */
DES_REGION_ADDR(0x0185AF98, 0x0185AF98)  /* vtable */
DES_REGION_ADDR(0x01866068, 0x01866068)  /* data kEquipSlotsVt */
DES_REGION_ADDR(0x01866570, 0x01866570)  /* data kInvTabsVt */
DES_REGION_ADDR(0x01867F50, 0x01867F50)  /* data kCursorVt */
DES_REGION_ADDR(0x018692C0, 0x018692C0)  /* data kStartTabVt */
DES_REGION_ADDR(0x018697B0, 0x018697B0)  /* data kShortcutVt */
DES_REGION_ADDR(0x018698A0, 0x018698A0)  /* data kHudDialogVt */
DES_REGION_ADDR(0x01869FB8, 0x01869FB8)  /* data kPromptVt */
DES_REGION_ADDR(0x0186A398, 0x0186A398)  /* data kOptionVt */
DES_REGION_ADDR(0x0186A968, 0x0186A968)  /* data kTitleVt */
DES_REGION_ADDR(0x0186BE58, 0x0186BE58)  /* data kProfileVt */
DES_REGION_ADDR(0x0186C318, 0x0186C318)  /* data kInventoryVt */
DES_REGION_ADDR(0x0186C688, 0x0186C688)  /* data kStatusVt */
DES_REGION_ADDR(0x0186C8A0, 0x0186C8A0)  /* data kDepositVt */
DES_REGION_ADDR(0x0186C9F8, 0x0186C9F8)  /* data kTakeVt */
DES_REGION_ADDR(0x0186DC08, 0x0186DC08)  /* data kShopVt */
DES_REGION_ADDR(0x0186DD88, 0x0186DD88)  /* data kRepairVt */
DES_REGION_ADDR(0x0186E1E0, 0x0186E1E0)  /* data kFadePlateVt */
DES_REGION_ADDR(0x0186EF60, 0x0186EF60)  /* data kSystemVt */
DES_REGION_ADDR(0x0186FBC0, 0x0186FBC0)  /* data kLoadingVt */
DES_REGION_ADDR(0x01870830, 0x01870830)  /* data kMenuTitleVt */
DES_REGION_ADDR(0x01870C30, 0x01870C18)  /* data kBackPlateVt */
DES_REGION_ADDR(0x018B4810, 0x018B47F8)  /* vtable */
DES_REGION_ADDR(0x018B4F98, 0x018B4F80)  /* vtable */
DES_REGION_ADDR(0x018C8DB4, 0x018C8BF8)  /* data kFrameDt */
DES_REGION_ADDR(0x018CEFB4, 0x018CEE0C)  /* data kCameraFov */
DES_REGION_ADDR(0x018CEFBC, 0x018CEE14)  /* data kCameraAspect */
DES_REGION_ADDR(0x018F96C0, 0x018F9698)  /* data kPreviewTurnStep */
DES_REGION_ADDR(0x0190433C, 0x0190430C)  /* data kContextAspect */
DES_REGION_ADDR(0x019AD3B0, 0x019AD3C4)  /* data kSoulsConsts, a slot of the TOC */
DES_REGION_ADDR(0x019AD4FC, 0x019AD510)  /* data kGameSlot, a slot of the TOC */
DES_REGION_ADDR(0x019AD560, 0x019AD574)  /* data kChrInsConsts, a slot of the TOC */
DES_REGION_ADDR(0x019AD694, 0x019AD6A8)  /* data kSignSlot, a slot of the TOC */
DES_REGION_ADDR(0x019AD7B4, 0x019AD7C8)  /* data kWorldSlot, a slot of the TOC */
DES_REGION_ADDR(0x019AD7BC, 0x019AD7D0)  /* data kDevConsts, a slot of the TOC */
DES_REGION_ADDR(0x019ADD50, 0x019ADD64)  /* data kMenusConsts, a slot of the TOC */
DES_REGION_ADDR(0x019ADE38, 0x019ADE4C)  /* data kScrollConsts, a slot of the TOC */
DES_REGION_ADDR(0x019ADF0C, 0x019ADF20)  /* data kMenuManConsts, a slot of the TOC */
DES_REGION_ADDR(0x019B5040, 0x019B5058)  /* data kToc, the TOC base (r2) */
DES_REGION_ADDR(0x019D8C88, 0x019D8D08)  /* data kLanguageIndex */
DES_REGION_ADDR(0x01AD6298, 0x01AD62C8)  /* data kFlipModeObj */
DES_REGION_ADDR(0x01AD62C8, 0x01AD62F8)  /* data kStepHeap */
DES_REGION_ADDR(0x01AD62E8, 0x01AD6318)  /* data kNetPool, the game's network memory */
DES_REGION_ADDR(0x01AD6358, 0x01AD6388)  /* data kLocalBase */
DES_REGION_ADDR(0x01AD6498, 0x01AD64C8)  /* data kArenaDebug */
DES_REGION_ADDR(0x01AD6530, 0x01AD6560)  /* data kArenaTemp */
DES_REGION_ADDR(0x01AD65B0, 0x01AD65E0)  /* data kArenaCoreRes */
DES_REGION_ADDR(0x01AD6638, 0x01AD6668)  /* data kArenaLua */
DES_REGION_ADDR(0x01AD66C0, 0x01AD66F0)  /* data kArenaNetwork */
DES_REGION_ADDR(0x01AD6748, 0x01AD6778)  /* data kArenaServer */
DES_REGION_ADDR(0x01AD67D0, 0x01AD6800)  /* data kArenaMenu */
DES_REGION_ADDR(0x01AD6858, 0x01AD6888)  /* data kArenaFfx */
DES_REGION_ADDR(0x01AD68E0, 0x01AD6910)  /* data kArenaMo */
DES_REGION_ADDR(0x01AD6960, 0x01AD6990)  /* data kArenaHavok */
DES_REGION_ADDR(0x01AD69E0, 0x01AD6A10)  /* data kArenaHgsys */
DES_REGION_ADDR(0x01AD6A68, 0x01AD6A98)  /* data kArenaIngame */
DES_REGION_ADDR(0x01AD6AF0, 0x01AD6B20)  /* data kArenaMain */
DES_REGION_ADDR(0x01B387B8, 0x01B387E8)  /* data kStepMan */
DES_REGION_ADDR(0x01B3A28C, 0x01B3A2BC)  /* data kRemoMan */
DES_REGION_ADDR(0x01B3D6E0, 0x01B3D710)  /* data kChrMan */
DES_REGION_ADDR(0x01B42A80, 0x01B42AB0)  /* data kLuaSystemA */
DES_REGION_ADDR(0x01B49BD8, 0x01B49C60)  /* data kLuaSystemB */
DES_REGION_ADDR(0x01B4B150, 0x01B4B1D8)  /* data kMenuSeMgr */
DES_REGION_ADDR(0x01B4EF9C, 0x01B4F02C)  /* data kPgdRoot */
