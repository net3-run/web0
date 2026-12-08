import { expect, test } from 'bun:test'
import reach from './graph.js'

test('reach collects the seeds and every node behind them', () => {
  const edge_map = new Map([
    ['a', ['b']],
    ['b', ['c', 'a']],
    ['d', ['d']]
  ])
  // A cycle ends the walk where it closes.
  expect([...reach(['a'], edge_map)].sort()).toEqual(['a', 'b', 'c'])
  expect([...reach(['d'], edge_map)]).toEqual(['d'])
  // A seed the map does not know is in the result on its own.
  expect([...reach(['x', 'b'], edge_map)].sort()).toEqual(['a', 'b', 'c', 'x'])
  expect([...reach([], edge_map)]).toEqual([])
})

test('reach tells whether the edges of a node lead back to it', () => {
  const edge_map = new Map([
    ['a', ['b']],
    ['b', ['a']],
    ['c', ['a']]
  ])
  expect(reach(edge_map.get('a'), edge_map).has('a')).toBe(true)
  expect(reach(edge_map.get('c'), edge_map).has('c')).toBe(false)
})
