//===========================================================================
// Open Work Work: Blizzard.j functions added after 1.29 that Reforged-era maps call.
// G_SpawnEntities loads this after Scripts\Blizzard.j in JASS_MODE_JASS_MISSING, so a data
// set that has them keeps its own. The natives they wrap come from the bundled common.txt.
// See docs/games/warcraft-3/reforged-maps.md.
//===========================================================================

function BlzSetUnitIntegerFieldBJ takes unit whichUnit, unitintegerfield whichField, integer value returns nothing
    call BlzSetUnitIntegerField(whichUnit, whichField, value)
endfunction

function BlzSetUnitRealFieldBJ takes unit whichUnit, unitrealfield whichField, real value returns nothing
    call BlzSetUnitRealField(whichUnit, whichField, value)
endfunction

function BlzSetUnitBooleanFieldBJ takes unit whichUnit, unitbooleanfield whichField, boolean value returns nothing
    call BlzSetUnitBooleanField(whichUnit, whichField, value)
endfunction

function BlzSetUnitStringFieldBJ takes unit whichUnit, unitstringfield whichField, string value returns nothing
    call BlzSetUnitStringField(whichUnit, whichField, value)
endfunction

function BlzSetUnitWeaponIntegerFieldBJ takes unit whichUnit, unitweaponintegerfield whichField, integer index, integer value returns nothing
    call BlzSetUnitWeaponIntegerField(whichUnit, whichField, index, value)
endfunction

function BlzSetUnitWeaponRealFieldBJ takes unit whichUnit, unitweaponrealfield whichField, integer index, real value returns nothing
    call BlzSetUnitWeaponRealField(whichUnit, whichField, index, value)
endfunction

function BlzSetUnitWeaponBooleanFieldBJ takes unit whichUnit, unitweaponbooleanfield whichField, integer index, boolean value returns nothing
    call BlzSetUnitWeaponBooleanField(whichUnit, whichField, index, value)
endfunction

function BlzSetUnitWeaponStringFieldBJ takes unit whichUnit, unitweaponstringfield whichField, integer index, string value returns nothing
    call BlzSetUnitWeaponStringField(whichUnit, whichField, index, value)
endfunction

// The editor's percentage becomes the native's fraction, as SetPlayerHandicapBJ does.
function SetPlayerHandicapReviveTimeBJ takes player whichPlayer, real handicapPercent returns nothing
    call SetPlayerHandicapReviveTime(whichPlayer, handicapPercent * 0.01)
endfunction

function BlzSetAbilityIntegerLevelFieldBJ takes ability whichAbility, abilityintegerlevelfield whichField, integer level, integer value returns boolean
    return BlzSetAbilityIntegerLevelField(whichAbility, whichField, level, value)
endfunction

function BlzSetAbilityRealLevelFieldBJ takes ability whichAbility, abilityreallevelfield whichField, integer level, real value returns boolean
    return BlzSetAbilityRealLevelField(whichAbility, whichField, level, value)
endfunction

function BlzSetAbilityBooleanLevelFieldBJ takes ability whichAbility, abilitybooleanlevelfield whichField, integer level, boolean value returns boolean
    return BlzSetAbilityBooleanLevelField(whichAbility, whichField, level, value)
endfunction

function BlzSetAbilityStringLevelFieldBJ takes ability whichAbility, abilitystringlevelfield whichField, integer level, string value returns boolean
    return BlzSetAbilityStringLevelField(whichAbility, whichField, level, value)
endfunction
