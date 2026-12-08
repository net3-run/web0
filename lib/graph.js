// The nodes a list reaches through `edge_map`, a Map of node -> [node]. The
// list itself is in the result, a node the map does not know too; a cycle
// ends the walk where it closes.
const reach = (name_li, edge_map) => {
  const out_set = new Set(),
    walk = (name) => {
      if (out_set.has(name)) return
      out_set.add(name)
      for (const dep of edge_map.get(name) ?? []) walk(dep)
    }
  name_li.forEach(walk)
  return out_set
}

export default reach
