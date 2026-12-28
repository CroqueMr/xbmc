// SPDX-License-Identifier: GPL-2.0-or-later
const assert = require('node:assert/strict');
const {studioEntry, assignedProfileLabel} = require('../system/cb1-studio/studio.js');

const player = {playing: true, serial: '4'};
const playback = {state: 'presented', generation: '7', revision: '8',
  circuit: 'dv-dv-master', effectiveId: '9007199254740993'};
const state = {player, playback, enabled: true};
const cinema = {id: '9007199254740993', name: 'Cinema', route: 3};
const other = {id: '9007199254740992', name: 'Cinema', route: 3};
const sdr = {id: '3', name: 'Cinema', route: 2};
const catalogue = {
  profiles: [other, sdr, cinema],
  circuits: [{key: playback.circuit, route: 3, advanced: true}, {key: 'dv-sdr', route: 2, advanced: true}],
  assignments: {[playback.circuit]: other.id}
};

// A manual override or mastering-peak rule wins over the default and local history.
const entry = (p, profiles = catalogue.profiles, choices) =>
  studioEntry({...state, playback: {...playback, ...p}}, {...catalogue, profiles}, choices, other.id);
assert.deepEqual(entry({}), {id: cinema.id});
assert.deepEqual(entry({effectiveId: '0'}, [cinema, sdr]), {id: cinema.id});
assert.deepEqual(entry({effectiveId: 0}), {page: 'choose'});
assert.deepEqual(entry({effectiveId: '0'}, [sdr]), {page: 'new', route: 3});
const legacy = {...cinema, curveEnabled: true};
assert.deepEqual(entry({effectiveId: 0}, [legacy, other]), {id: other.id});
assert.deepEqual(entry({}, [legacy, other]), {id: legacy.id});
assert.deepEqual(entry({effectiveId: sdr.id}), {page: 'profiles'});
assert.deepEqual(entry({effectiveId: '404'}), {page: 'profiles'});
assert.deepEqual(entry({state: 'pending'}), {page: 'profiles'});
assert.deepEqual(entry({liveActive: true}), {page: 'profiles'});

const choices = {serial: player.serial, generation: playback.generation, revision: playback.revision,
  current: 1, options: [{value: 1, circuit: 'dv-sdr'}], effectiveId: sdr.id, fallback: true};
assert.deepEqual(entry({}, undefined, choices), {id: sdr.id});
for (const key of ['serial', 'generation', 'revision'])
  assert.deepEqual(entry({}, undefined, {...choices, [key]: '1'}), {id: cinema.id});
assert.deepEqual(entry({}, undefined, {...choices, transaction: {state: 'pending'}}), {page: 'profiles'});
assert.deepEqual(entry({}, undefined, {...choices, options: [{value: 1, legacy: true}]}), {id: other.id});

const idle = {player: {playing: false}};
assert.deepEqual(studioEntry(idle, catalogue, null, other.id), {id: other.id});
assert.deepEqual(studioEntry(idle, catalogue, null, 'deleted'), {page: 'profiles'});
assert.deepEqual(studioEntry(idle, {profiles: []}), {page: 'new'});
assert.deepEqual(studioEntry({...state, enabled: false}, catalogue, null, sdr.id), {id: sdr.id});
assert.deepEqual(studioEntry({...state, videoInfo: {input: {readOnly: true}}}, catalogue, null, sdr.id), {id: sdr.id});

// Translate the empty assignment, never the text a user chose for a profile.
const translated = text => ({'None':'Aucun','Not supported':'Non pris en charge','Unavailable':'Indisponible'})[text] || text;
const assignments = {profiles:[{id:'4',name:'None'}],assignments:{empty:'0',selected:'4'}};
assert.equal(assignedProfileLabel(assignments,'empty',translated), 'Aucun');
assert.equal(assignedProfileLabel(assignments,'selected',translated), 'None');
assert.equal(assignedProfileLabel(assignments,'unknown',translated), 'Indisponible');
assert.equal(assignedProfileLabel(assignments,null,translated), 'Non pris en charge');
assert.equal(assignedProfileLabel(assignments,'empty'), 'None');
