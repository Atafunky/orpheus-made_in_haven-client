#pragma once

// =============================================================================
// statescript_graph.hpp - lazy loader for the Overwatch statescript graph
// database (game_graphs_*.json.gz).
//
// LoadDatabase() only reads the file and indexes the top-level "graphs" array
// (plus the small roots/mode_scripts metadata tables). Each graph is parsed on
// demand by EnsureGraphLoaded() when the editor actually needs its nodes,
// sockets, links and containers.
//
// Graph object shape:
//   nodes      - statescript items (entries, states, actions) with serialized
//                fields; every object with a "$" class and "links" array is a
//                socket. Direction comes from the STU schema when available
//                (STUStatescriptInputPlug / STUStatescriptOutputPlug).
//   links      - socket connections, stored inside sockets as
//                [[targetItem, targetSocketPath], ...]
//   containers - state groups / subgraphs, membership via m_0B1AA8CA.item.
// =============================================================================

#include "stu/def.h"

#include <cstddef>
#include <filesystem>
#include <unordered_map>
#include <string>
#include <vector>

namespace statescript
{
struct Pin
{
  std::string field;       // socket path, e.g. "m_beginPlug" or "m_AC8CB6BC[0]"
  std::string label;       // text shown next to the pin
  std::string valueClass;  // serialized "$" class
  std::string valueText;   // un-truncated config value (for config pins)
  bool input = true;       // pin is present on the input side
  bool output = false;     // pin is present on the output side
  bool flow = false;       // true for statescript socket pins
  bool config = false;     // true for readable config fields (value pins)
  bool hasIncoming = false;
  bool hasOutgoing = false;
};

struct Node
{
  int item = 0;            // "pos": index of the item in the flat item list
  int uid = 0;
  int rid = 0;
  int stateIndex = -1;     // index into the statescript "states" list
  int remoteIndex = -1;    // index into the statescript "remote" list
  bool clientOnly = false;
  bool serverOnly = false;
  int container = -1;      // item index of the owning container, -1 if none
  std::string className;
  std::string displayName; // possible node name loaded from data/statescript_node_names.txt
  std::string title;
  std::vector<Pin> inputs;
  std::vector<Pin> outputs;
};

struct Link
{
  int fromNode = -1;
  std::string fromField;   // source socket path
  int toNode = -1;
  std::string toField;     // target socket path
};

struct Container
{
  int item = 0;
  std::string className;
  std::vector<int> members;    // indices into Graph::nodes
};

struct Graph
{
  int arrayIndex = -1;     // position in top-level "graphs"
  int index = -1;          // game graph id (graph.index, not the array index)
  bool isRoot = false;     // graph.index is listed in top-level roots.graphs
  std::vector<std::string> modeScripts;    // mode_scripts ids referencing it

  bool loaded = false;     // nodes/links/containers have been parsed
  std::string error;       // per-graph parse error (when loaded == false)

  int totalItems = 0;
  int entryCount = 0;
  int stateCount = 0;
  int remoteCount = 0;
  int containerCount = 0;
  int socketCount = 0;
  int invalidLinkCount = 0;

  std::vector<Node> nodes;
  std::vector<Link> links;
  std::vector<Container> containers;
};

struct GraphSpan
{
  std::size_t begin = 0;
  std::size_t end = 0;
};

struct ResourcePaths
{
  std::filesystem::path graph;
  std::filesystem::path schema;
  std::filesystem::path nodeNames;
};

struct Database
{
  ResourcePaths paths;
  stu::Schema schema;
  std::unordered_map<std::string, std::string> nodeNames;
  std::string error;
  bool loaded = false;
  bool schemaLoaded = false;
  std::string schemaError;

  int graphCount = 0;
  int loadedGraphCount = 0;
  int totalNodes = 0;      // sum over loaded graphs
  int totalSockets = 0;    // sum over loaded graphs
  int totalLinks = 0;      // sum over loaded graphs
  int rootCount = 0;
  int modeScriptCount = 0;

  std::vector<Graph> graphs;       // metadata for every graph
  std::vector<GraphSpan> spans;    // top-level "graphs" element offsets
  std::string source;              // decompressed JSON text (kept for lazy parse)
};

// Reads and indexes game_graphs_*.json.gz (gzip or plain JSON). Individual
// graphs stay unloaded until EnsureGraphLoaded() is called. Returns false and
// fills out.error on any I/O or top-level parse error.
bool LoadDatabase(const ResourcePaths &paths, Database &out);

// Parses the graph at database.graphs[arrayIndex] if it has not been loaded
// yet. Returns false and fills out.error on parse/build failure.
bool EnsureGraphLoaded(Database &database, int arrayIndex);
}    // namespace statescript
