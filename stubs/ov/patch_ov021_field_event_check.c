/*
 * patches: src/game/ov021/field_event_check.c FIELD_EVENT_CHECK_FindPartyMemberWithMove FIELDMAP_GetHeapSizeForMapType FIELD_EVENT_CHECK_StartConnectEvent
 *
 * FIELDMAP_GetHeapSizeForMapType: the field heap's size for the zone's map
 * type, from the map type table as the game reads it, plus the room of the
 * two more map blocks the one-screen layout loads (sdk/map_edges.c).
 *
 * The field's A check for a move (Surf at the water's edge, Waterfall at a
 * waterfall): the first party Pokemon that knows the move uses it, or none
 * (6).  The port asks mods about each Pokemon in turn (move.known, site
 * front tile, sdk/mod_event_v6.c): a mod can let a Pokemon use a move it
 * has not learned, or keep one from using a move it has.  With no mod and
 * no test switch the answer is the game's own, Pokemon by Pokemon.  An egg
 * is skipped before anything is asked, as the game does.
 *
 * symbols:
 *   GAME_DATA_GetMyParty  0x02012934  thumb
 *   POKEPARTY_GetCount  0x0201AA18  thumb
 *   POKEPARTY_GetMember  0x0201AB28  thumb
 *   POKE_TOOL_GetPartyValue  0x02017E1C  thumb
 *   FIELDMAP_GetMapType  0x02189B28  thumb  ov021
 *   sMapTypeTable  0x021D3700  data  a4
 *   FIELDMAP_GetZoneId  0x02188C9C  thumb  ov021
 *   EVENTDATA_SYSTEM_GetConnectData  0x021625CC  thumb  ov010
 *   EVENTDATA_SYSTEM_GetConnectGridExitOffset  0x021626A8  thumb  ov010
 *   EVENTDATA_SYSTEM_GetConnectExitType  0x021626E8  thumb  ov010
 *   EVENT_MAPCHANGE_CreateExitWarpEventNoEntranceUpdate  0x02185410  thumb  ov020
 *   EVENT_MAPCHANGE_CreateExitWarpEvent  0x02185360  thumb  ov020
 */

typedef unsigned int u32;

extern void *GAME_DATA_GetMyParty(void *gameData);
extern u32   POKEPARTY_GetCount(void *party);
extern void *POKEPARTY_GetMember(void *party, u32 pos);
extern u32   POKE_TOOL_GetPartyValue(void *pp, u32 paramId, u32 arg);
/* sdk/mod_event_v6.c: the mods' answer (move.known) */
extern int bw_mod_move_known_ask(int slot, int species, int move, int site, int known);

int FIELD_EVENT_CHECK_FindPartyMemberWithMove(void *gameData, u32 move)
{
    void *party = GAME_DATA_GetMyParty(gameData);
    int memberCount = (int)POKEPARTY_GetCount(party);
    int index;

    for (index = 0; index < memberCount; index++) {
        void *member = POKEPARTY_GetMember(party, (u32)index);
        int known;

        if (POKE_TOOL_GetPartyValue(member, 0x4C, 0) != 0) {
            continue;                   /* an egg: never asked */
        }
        known = move == POKE_TOOL_GetPartyValue(member, 0x36, 0) || move == POKE_TOOL_GetPartyValue(member, 0x37, 0)
                || move == POKE_TOOL_GetPartyValue(member, 0x38, 0) || move == POKE_TOOL_GetPartyValue(member, 0x39, 0);
        if (bw_mod_move_known_ask(index, (int)POKE_TOOL_GetPartyValue(member, 0x05, 0), (int)move, 0, known)) {
            return index;
        }
    }
    return 6;
}

/* FieldMapTypeEntry (src/game/ov021/fieldmap_types.h): the mapper's setup words, then the control table's */
typedef struct HeapMapTypeEntry {
    unsigned int typeParam[5];          /* 0x00: cell size, layer height, cols | rows << 16, layout, archive */
    unsigned short matrixWidth;
    unsigned short matrixHeight;
    unsigned int matrixCount;
    void *matrixGrid;
    unsigned int enabled;
    unsigned int blockLoadMax;
    unsigned int texSetId;
    unsigned int itaAnimeId;
    unsigned int itpAnimeId;
    unsigned int typeParamTail[2];      /* 0x34: the block buffer's size, the draw reserve */
    const void *ctrlFuncs;
    unsigned int useMatrix;
    unsigned int extra;                 /* the field heap's size */
} HeapMapTypeEntry;

extern HeapMapTypeEntry sMapTypeTable[];
extern u32 FIELDMAP_GetMapType(u32 zoneId);
/* sdk/map_edges.c: the room of the blocks the one-screen layout adds (the zone: a small map's cells outside it) */
extern unsigned eidos_map_edges_heap(unsigned cols, unsigned rows, unsigned layout, unsigned block_buffer,
                                     unsigned zone);

int FIELDMAP_GetHeapSizeForMapType(int zoneId)
{
    const HeapMapTypeEntry *e = &sMapTypeTable[(int)FIELDMAP_GetMapType((u32)zoneId)];

    return (int)(e->extra + eidos_map_edges_heap(e->typeParam[2] & 0xFFFFu, e->typeParam[2] >> 16, e->typeParam[3],
                                                 e->typeParamTail[0], (unsigned)zoneId));
}

typedef unsigned short u16;
typedef unsigned char u8;
struct GameEvent;
typedef struct ConnectVecFx32 {
    int x, y, z;
} ConnectVecFx32;

typedef struct ConnectEventInput {
    u16 heapId;
    u16 heapIdPad;
    void *gameSystem;
    void *gameData;
    void *eventData;
} ConnectEventInput;

extern u32   FIELDMAP_GetZoneId(void *fieldMap);
extern void *EVENTDATA_SYSTEM_GetConnectData(void *eventData, u16 connectId);
extern int   EVENTDATA_SYSTEM_GetConnectGridExitOffset(void *connect, ConnectVecFx32 *pos);
extern u8    EVENTDATA_SYSTEM_GetConnectExitType(void *connect);
extern struct GameEvent *EVENT_MAPCHANGE_CreateExitWarpEventNoEntranceUpdate(void *gameSystem, void *fieldMap, void *connect, int exitOffset);
extern struct GameEvent *EVENT_MAPCHANGE_CreateExitWarpEvent(void *gameSystem, void *fieldMap, void *connect, int exitOffset);
/* sdk/world_portal.c */
extern int world_portal_should_intercept(u16 src_zone, u16 connect_id);
extern int world_portal_try_cross(void *field_map, u16 src_zone, u16 connect_id,
                                  int *player_x_fx, int *player_y_fx, int *player_z_fx);

struct GameEvent *FIELD_EVENT_CHECK_StartConnectEvent(ConnectEventInput *input, void *fieldMap, int connectId, ConnectVecFx32 *pos)
{
    void *connect;
    int exitOffset;

    if (pos != 0) {
        u16 zoneId = (u16)FIELDMAP_GetZoneId(fieldMap);
        if (world_portal_should_intercept(zoneId, (u16)connectId)) {
            /* Seamless world portals do not warp on connect touch; the player
             * walks linearly across the seam and rebases with 0px displacement
             * via world_portal_check_step_rebase(). */
            return 0;
        }
    }

    connect = EVENTDATA_SYSTEM_GetConnectData(input->eventData, (u16)connectId);
    if (pos != 0)
        exitOffset = EVENTDATA_SYSTEM_GetConnectGridExitOffset(connect, pos);
    else
        exitOffset = 0;
    if (EVENTDATA_SYSTEM_GetConnectExitType(connect) == 6)
        return EVENT_MAPCHANGE_CreateExitWarpEventNoEntranceUpdate(input->gameSystem, fieldMap, connect, exitOffset);
    else
        return EVENT_MAPCHANGE_CreateExitWarpEvent(input->gameSystem, fieldMap, connect, exitOffset);
}
