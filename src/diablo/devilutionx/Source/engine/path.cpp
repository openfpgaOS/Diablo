/**
 * @file path.cpp
 *
 * Implementation of the path finding algorithms.
 */
#include "engine/path.h"

#include <array>
#include <cstdint>
#ifdef OPENFPGAOS
#include <cstring>
#include <iterator>
#endif

#include <function_ref.hpp>

#include "levels/gendung.h"
#include "lighting.h"
#include "objects.h"

namespace devilution {
namespace {

#ifdef OPENFPGAOS

/* [of] The A* search of the original (below), laid out for this CPU. It visits the same tiles in the same order and
 * finds the same paths, including the paths it does not find because it runs out of nodes.
 *
 * - TileInfo has one word per tile: the answer of posOk and the node. posOk only reads state that a search does not
 *   change, so one answer per search is enough. The word also holds the number of the search, so nothing needs clearing.
 * - The frontier is the same list in the same order, sorted by f when a node is added. A node whose costs shrink later
 *   keeps its place. Steps[] has the nodes whose f is larger than that of all nodes before them. A new node always goes
 *   in front of one of these (or to the end), so a few compares replace the walk along the list.
 * - A diagonal step needs two of the four straight neighbours of a tile: those are looked up once per tile. */

constexpr unsigned MaxPathNodes = 300;
constexpr uint16_t NoNode = 0;
constexpr unsigned FirstNode = 2; // the original uses two nodes as heads of its lists

struct PathNode {
	uint8_t f;
	uint8_t h;
	uint8_t g;
	uint8_t numChildren;
	int16_t x;
	int16_t y;
	uint16_t parent;
	uint16_t next;
	uint16_t prev;
	uint16_t children[8];
	bool visited;

	[[nodiscard]] Point position() const
	{
		return Point { x, y };
	}
};
static_assert(sizeof(PathNode) == 32);

PathNode Nodes[MaxPathNodes];
unsigned NumNodes;

uint32_t TileInfo[MAXDUNX][MAXDUNY]; // number of the search << 11 | flags | node
uint32_t SearchNumber;
constexpr unsigned SearchShift = 11;
constexpr uint32_t PosKnown = 1U << 10;
constexpr uint32_t PosIsOk = 1U << 9;
constexpr uint32_t NodeMask = (1U << 9) - 1;
static_assert(MaxPathNodes <= NodeMask);

uint16_t FrontierHead;
uint16_t FrontierTail;
uint16_t Steps[256]; // the last one is the head of the frontier
unsigned NumSteps;

void AddStep(unsigned at, uint16_t node)
{
	for (unsigned i = NumSteps; i > at; --i)
		Steps[i] = Steps[i - 1];
	Steps[at] = node;
	++NumSteps;
}

/** Finds the steps from `node` up to the next one that is known; `below` is the f of the step before, `last` the largest f possible there. */
void FindSteps(unsigned at, uint16_t node, int below, int last)
{
	const uint16_t end = at != 0 ? Steps[at - 1] : NoNode;
	for (; node != end && below < last; node = Nodes[node].next) {
		if (Nodes[node].f > below) {
			below = Nodes[node].f;
			AddStep(at, node);
		}
	}
}

/** Puts a node in front of the first one with the same or a larger f. */
void AddToFrontier(uint16_t index)
{
	PathNode &node = Nodes[index];
	const uint8_t f = node.f;
	unsigned at = NumSteps;
	while (at != 0 && Nodes[Steps[at - 1]].f < f)
		--at;
	const uint16_t next = at != 0 ? Steps[at - 1] : NoNode;
	uint16_t &back = next != NoNode ? Nodes[next].prev : FrontierTail;
	node.next = next;
	node.prev = back;
	(back != NoNode ? Nodes[back].next : FrontierHead) = index;
	back = index;
	if (next != NoNode && Nodes[next].f == f)
		Steps[at - 1] = index;
	else
		AddStep(at, index);
}

/** Takes the first node off the frontier and marks it as visited. */
uint16_t NextFromFrontier()
{
	const uint16_t index = FrontierHead;
	if (index == NoNode)
		return NoNode;
	PathNode &node = Nodes[index];
	node.visited = true;
	FrontierHead = node.next;
	(FrontierHead != NoNode ? Nodes[FrontierHead].prev : FrontierTail) = NoNode;
	--NumSteps;
	FindSteps(NumSteps, FrontierHead, -1, node.f);
	return index;
}

/** Sets f of a node. On the frontier it stays where it is. */
void SetTotalCost(uint16_t index, uint8_t f)
{
	PathNode &node = Nodes[index];
	const uint8_t old = node.f;
	node.f = f;
	if (node.visited || f == old)
		return;
	if (f > old) { // only when the 8-bit sum has passed 255
		NumSteps = 0;
		FindSteps(0, FrontierHead, -1, 255);
		return;
	}
	for (unsigned at = NumSteps; at-- != 0;) {
		if (Steps[at] != index)
			continue;
		--NumSteps;
		for (unsigned i = at; i < NumSteps; ++i)
			Steps[i] = Steps[i + 1];
		FindSteps(at, index, at < NumSteps ? Nodes[Steps[at]].f : -1, old);
		return;
	}
}

/** Twice the length of a step to a neighbour, 3 stands for 2 * sqrt(2). */
int StepCost(Point from, Point to)
{
	return from.x == to.x || from.y == to.y ? 2 : 3;
}

/** A visited node has become cheaper: passes that on to the nodes behind it. */
void UpdateCosts(uint16_t first)
{
	static uint16_t stack[2 * MaxPathNodes];
	unsigned size = 0;
	stack[size++] = first;
	while (size != 0) {
		const uint16_t index = stack[--size];
		const PathNode &from = Nodes[index];
		for (unsigned i = 0; i < from.numChildren; ++i) {
			const uint16_t child = from.children[i];
			PathNode &to = Nodes[child];
			const int g = from.g + StepCost(from.position(), to.position());
			if (g < to.g && path_solid_pieces(from.position(), to.position())) {
				to.parent = index;
				to.g = static_cast<uint8_t>(g);
				SetTotalCost(child, static_cast<uint8_t>(to.g + to.h));
				if (size < std::size(stack))
					stack[size++] = child;
			}
		}
	}
}

/** Heuristic: estimated cost of the way. */
int GetHeuristicCost(Point startPosition, Point destinationPosition)
{
	return 2 * startPosition.ManhattanDistance(destinationPosition);
}

uint16_t AddNode(uint16_t parent, Point position, int g, Point destination)
{
	const auto index = static_cast<uint16_t>(NumNodes++);
	PathNode &node = Nodes[index];
	node.h = static_cast<uint8_t>(GetHeuristicCost(position, destination));
	node.g = static_cast<uint8_t>(g);
	node.f = static_cast<uint8_t>(g + node.h);
	node.numChildren = 0;
	node.x = static_cast<int16_t>(position.x);
	node.y = static_cast<int16_t>(position.y);
	node.parent = parent;
	node.visited = false;
	AddToFrontier(index);
	return index;
}

/** A step in the order of PathDirs. */
struct Step {
	int8_t x;
	int8_t y;
	uint8_t cost;   // twice the length, 3 stands for 2 * sqrt(2)
	uint8_t passes; // the straight neighbours a diagonal step passes: 1 = x - 1, 2 = x + 1, 4 = y - 1, 8 = y + 1
	int16_t offset; // in arrays with one element per tile
};
constexpr Step PathSteps[8] = {
	{ -1, -1, 3, 1 | 4, -MAXDUNY - 1 },
	{ -1, 1, 3, 1 | 8, -MAXDUNY + 1 },
	{ 1, -1, 3, 2 | 4, MAXDUNY - 1 },
	{ 1, 1, 3, 2 | 8, MAXDUNY + 1 },
	{ -1, 0, 2, 0, -MAXDUNY },
	{ 0, -1, 2, 0, -1 },
	{ 1, 0, 2, 0, MAXDUNY },
	{ 0, 1, 2, 0, 1 },
};

unsigned SolidNeighbours(Point position, bool inside)
{
	if (inside) {
		const uint16_t *piece = &dPiece[position.x][position.y];
		const auto solid = [piece](int offset) { return HasAnyOf(SOLData[piece[offset]], TileProperties::Solid); };
		return (solid(-MAXDUNY) ? 1 : 0) | (solid(MAXDUNY) ? 2 : 0) | (solid(-1) ? 4 : 0) | (solid(1) ? 8 : 0);
	}
	return (IsTileNotSolid(position + Displacement { -1, 0 }) ? 0 : 1)
	    | (IsTileNotSolid(position + Displacement { 1, 0 }) ? 0 : 2)
	    | (IsTileNotSolid(position + Displacement { 0, -1 }) ? 0 : 4)
	    | (IsTileNotSolid(position + Displacement { 0, 1 }) ? 0 : 8);
}

/** Tries a step in every direction. Returns false if there are no nodes left. */
bool VisitNeighbours(tl::function_ref<bool(Point)> posOk, uint16_t index, Point destination)
{
	PathNode &from = Nodes[index];
	const Point position = from.position();
	const bool inside = position.x >= 1 && position.x < MAXDUNX - 1 && position.y >= 1 && position.y < MAXDUNY - 1;
	uint32_t *const here = inside ? &TileInfo[position.x][position.y] : nullptr;
	const uint32_t search = SearchNumber << SearchShift;
	const unsigned solid = SolidNeighbours(position, inside);
	uint16_t *child = from.children;
	for (const Step &step : PathSteps) {
		const Point tile = position + Displacement { step.x, step.y };
		uint32_t outside = 0;
		uint32_t *info = &outside;
		uint32_t state = search;
		if (inside || InDungeonBounds(tile)) {
			info = inside ? here + step.offset : &TileInfo[tile.x][tile.y];
			if (((*info ^ search) >> SearchShift) == 0)
				state = *info;
		} else {
			for (unsigned i = FirstNode; i < NumNodes; ++i) {
				if (Nodes[i].position() == tile)
					state |= i;
			}
		}
		if ((state & PosKnown) == 0) {
			state |= PosKnown | (posOk(tile) ? PosIsOk : 0);
			*info = state;
		}
		const bool ok = (state & PosIsOk) != 0;
		if (ok ? (solid & step.passes) != 0 : tile != destination)
			continue;
		const int g = from.g + step.cost;
		uint16_t node = state & NodeMask;
		if (node == NoNode) {
			if (NumNodes >= MaxPathNodes)
				return false;
			node = AddNode(index, tile, g, destination);
			*info = state | node;
			*child++ = node;
			continue;
		}
		*child++ = node;
		PathNode &to = Nodes[node];
		if (g < to.g && (ok || path_solid_pieces(position, tile))) {
			to.parent = index;
			to.g = static_cast<uint8_t>(g);
			SetTotalCost(node, static_cast<uint8_t>(to.g + to.h));
			if (to.visited) {
				from.numChildren = static_cast<uint8_t>(child - from.children);
				UpdateCosts(node);
			}
		}
	}
	from.numChildren = static_cast<uint8_t>(child - from.children);
	return true;
}

/**
 * Returns a number representing the direction from a starting tile to a neighbouring tile.
 *
 * Used in the pathfinding code, each step direction is assigned a number like this:
 *       dx
 *     -1 0 1
 *     +-----
 *   -1|5 1 6
 * dy 0|2 0 3
 *    1|8 4 7
 */
int8_t GetPathDirection(Point startPosition, Point destinationPosition)
{
	constexpr int8_t PathDirections[9] = { 5, 1, 6, 2, 0, 3, 8, 4, 7 };
	return PathDirections[3 * (destinationPosition.y - startPosition.y) + 4 + destinationPosition.x - startPosition.x];
}

#else

constexpr size_t MaxPathNodes = 300;

struct PathNode {
	static constexpr uint16_t InvalidIndex = std::numeric_limits<uint16_t>::max();
	static constexpr size_t MaxChildren = 8;

	int16_t x = 0;
	int16_t y = 0;
	uint16_t parentIndex = InvalidIndex;
	uint16_t childIndices[MaxChildren] = { InvalidIndex, InvalidIndex, InvalidIndex, InvalidIndex, InvalidIndex, InvalidIndex, InvalidIndex, InvalidIndex };
	uint16_t nextNodeIndex = InvalidIndex;
	uint8_t f = 0;
	uint8_t h = 0;
	uint8_t g = 0;

	[[nodiscard]] Point position() const
	{
		return Point { x, y };
	}

	void addChild(uint16_t childIndex)
	{
		size_t index = 0;
		for (; index < MaxChildren; ++index) {
			if (childIndices[index] == InvalidIndex)
				break;
		}
		assert(index < MaxChildren);
		childIndices[index] = childIndex;
	}
};

PathNode PathNodes[MaxPathNodes];

/** A linked list of the A* frontier, sorted by distance */
PathNode *Path2Nodes;


/**
 * @brief return a node for a position on the frontier, or NULL if not found
 */
uint16_t GetNode1(Point targetPosition)
{
	uint16_t result = Path2Nodes->nextNodeIndex;
	while (result != PathNode::InvalidIndex) {
		if (PathNodes[result].position() == targetPosition)
			return result;
		result = PathNodes[result].nextNodeIndex;
	}
	return PathNode::InvalidIndex;
}

/**
 * @brief insert `front` node into the frontier (keeping the frontier sorted by total distance)
 */
void NextNode(uint16_t front)
{
	if (Path2Nodes->nextNodeIndex == PathNode::InvalidIndex) {
		Path2Nodes->nextNodeIndex = front;
		return;
	}

	PathNode *current = Path2Nodes;
	uint16_t nextIndex = Path2Nodes->nextNodeIndex;
	const uint8_t maxF = PathNodes[front].f;
	while (nextIndex != PathNode::InvalidIndex && PathNodes[nextIndex].f < maxF) {
		current = &PathNodes[nextIndex];
		nextIndex = current->nextNodeIndex;
	}
	PathNodes[front].nextNodeIndex = nextIndex;
	current->nextNodeIndex = front;
}

/** A linked list of all visited nodes */
PathNode *VisitedNodes;

/**
 * @brief return a node for this position if it was visited, or NULL if not found
 */
uint16_t GetNode2(Point targetPosition)
{
	uint16_t result = VisitedNodes->nextNodeIndex;
	while (result != PathNode::InvalidIndex) {
		if (PathNodes[result].position() == targetPosition)
			return result;
		result = PathNodes[result].nextNodeIndex;
	}
	return result;
}

/**
 * @brief get the next node on the A* frontier to explore (estimated to be closest to the goal), mark it as visited, and return it
 */
uint16_t GetNextPath()
{
	uint16_t result = Path2Nodes->nextNodeIndex;
	if (result == PathNode::InvalidIndex) {
		return result;
	}

	Path2Nodes->nextNodeIndex = PathNodes[result].nextNodeIndex;
	PathNodes[result].nextNodeIndex = VisitedNodes->nextNodeIndex;
	VisitedNodes->nextNodeIndex = result;
	return result;
}

/** the number of in-use nodes in path_nodes */
uint32_t gdwCurNodes;
/**
 * @brief zero one of the preallocated nodes and return a pointer to it, or NULL if none are available
 */
uint16_t NewStep()
{
	if (gdwCurNodes >= MaxPathNodes)
		return PathNode::InvalidIndex;

	PathNodes[gdwCurNodes] = {};
	return gdwCurNodes++;
}

/** A stack for recursively searching nodes */
uint16_t pnode_tblptr[MaxPathNodes];
/** size of the pnode_tblptr stack */
uint32_t gdwCurPathStep;
/**
 * @brief push pPath onto the pnode_tblptr stack
 */
void PushActiveStep(uint16_t pPath)
{
	assert(gdwCurPathStep < MaxPathNodes);
	pnode_tblptr[gdwCurPathStep] = pPath;
	gdwCurPathStep++;
}

/**
 * @brief pop and return a node from the pnode_tblptr stack
 */
uint16_t PopActiveStep()
{
	gdwCurPathStep--;
	return pnode_tblptr[gdwCurPathStep];
}

/**
 * @brief return 2 if pPath is horizontally/vertically aligned with (dx,dy), else 3
 *
 * This approximates that diagonal movement on a square grid should have a cost
 * of sqrt(2). That's approximately 1.5, so they multiply all step costs by 2,
 * except diagonal steps which are times 3
 */
int CheckEqual(Point startPosition, Point destinationPosition)
{
	if (startPosition.x == destinationPosition.x || startPosition.y == destinationPosition.y)
		return 2;

	return 3;
}

/**
 * @brief update all path costs using depth-first search starting at pPath
 */
void SetCoords(uint16_t pPath)
{
	PushActiveStep(pPath);
	// while there are path nodes to check
	while (gdwCurPathStep > 0) {
		uint16_t pathOldIndex = PopActiveStep();
		const PathNode &pathOld = PathNodes[pathOldIndex];
		for (uint16_t childIndex : pathOld.childIndices) {
			if (childIndex == PathNode::InvalidIndex)
				break;
			PathNode &pathAct = PathNodes[childIndex];

			if (pathOld.g + CheckEqual(pathOld.position(), pathAct.position()) < pathAct.g) {
				if (path_solid_pieces(pathOld.position(), pathAct.position())) {
					pathAct.parentIndex = pathOldIndex;
					pathAct.g = pathOld.g + CheckEqual(pathOld.position(), pathAct.position());
					pathAct.f = pathAct.g + pathAct.h;
					PushActiveStep(childIndex);
				}
			}
		}
	}
}

/**
 * Returns a number representing the direction from a starting tile to a neighbouring tile.
 *
 * Used in the pathfinding code, each step direction is assigned a number like this:
 *       dx
 *     -1 0 1
 *     +-----
 *   -1|5 1 6
 * dy 0|2 0 3
 *    1|8 4 7
 */
int8_t GetPathDirection(Point startPosition, Point destinationPosition)
{
	constexpr int8_t PathDirections[9] = { 5, 1, 6, 2, 0, 3, 8, 4, 7 };
	return PathDirections[3 * (destinationPosition.y - startPosition.y) + 4 + destinationPosition.x - startPosition.x];
}

/**
 * @brief heuristic, estimated cost from startPosition to destinationPosition.
 */
int GetHeuristicCost(Point startPosition, Point destinationPosition)
{
	// see path_check_equal for why this is times 2
	return 2 * startPosition.ManhattanDistance(destinationPosition);
}

/**
 * @brief add a step from pPath to destination, return 1 if successful, and update the frontier/visited nodes accordingly
 *
 * @param pathIndex index of the current path node
 * @param candidatePosition expected to be a neighbour of the current path node position
 * @param destinationPosition where we hope to end up
 * @return true if step successfully added, false if we ran out of nodes to use
 */
bool ParentPath(uint16_t pathIndex, Point candidatePosition, Point destinationPosition)
{
	PathNode &path = PathNodes[pathIndex];
	int nextG = path.g + CheckEqual(path.position(), candidatePosition);

	// 3 cases to consider
	// case 1: (dx,dy) is already on the frontier
	uint16_t dxdyIndex = GetNode1(candidatePosition);
	if (dxdyIndex != PathNode::InvalidIndex) {
		path.addChild(dxdyIndex);
		PathNode &dxdy = PathNodes[dxdyIndex];
		if (nextG < dxdy.g) {
			if (path_solid_pieces(path.position(), candidatePosition)) {
				// we'll explore it later, just update
				dxdy.parentIndex = pathIndex;
				dxdy.g = nextG;
				dxdy.f = nextG + dxdy.h;
			}
		}
	} else {
		// case 2: (dx,dy) was already visited
		dxdyIndex = GetNode2(candidatePosition);
		if (dxdyIndex != PathNode::InvalidIndex) {
			path.addChild(dxdyIndex);
			PathNode &dxdy = PathNodes[dxdyIndex];
			if (nextG < dxdy.g && path_solid_pieces(path.position(), candidatePosition)) {
				// update the node
				dxdy.parentIndex = pathIndex;
				dxdy.g = nextG;
				dxdy.f = nextG + dxdy.h;
				// already explored, so re-update others starting from that node
				SetCoords(dxdyIndex);
			}
		} else {
			// case 3: (dx,dy) is totally new
			dxdyIndex = NewStep();
			if (dxdyIndex == PathNode::InvalidIndex)
				return false;
			PathNode &dxdy = PathNodes[dxdyIndex];
			dxdy.parentIndex = pathIndex;
			dxdy.g = nextG;
			dxdy.h = GetHeuristicCost(candidatePosition, destinationPosition);
			dxdy.f = nextG + dxdy.h;
			dxdy.x = static_cast<int16_t>(candidatePosition.x);
			dxdy.y = static_cast<int16_t>(candidatePosition.y);
			// add it to the frontier
			NextNode(dxdyIndex);
			path.addChild(dxdyIndex);
		}
	}
	return true;
}

/**
 * @brief perform a single step of A* bread-first search by trying to step in every possible direction from pPath with goal (x,y). Check each step with PosOk
 *
 * @return false if we ran out of preallocated nodes to use, else true
 */
bool GetPath(tl::function_ref<bool(Point)> posOk, uint16_t pathIndex, Point destination)
{
	for (Displacement dir : PathDirs) {
		const PathNode &path = PathNodes[pathIndex];
		const Point tile = path.position() + dir;
		const bool ok = posOk(tile);
		if ((ok && path_solid_pieces(path.position(), tile)) || (!ok && tile == destination)) {
			if (!ParentPath(pathIndex, tile, destination))
				return false;
		}
	}

	return true;
}

#endif // OPENFPGAOS

} // namespace

bool IsTileNotSolid(Point position)
{
	if (!InDungeonBounds(position)) {
		return false;
	}

	return !TileHasAny(dPiece[position.x][position.y], TileProperties::Solid);
}

bool IsTileSolid(Point position)
{
	if (!InDungeonBounds(position)) {
		return false;
	}

	return TileHasAny(dPiece[position.x][position.y], TileProperties::Solid);
}

bool IsTileWalkable(Point position, bool ignoreDoors)
{
	Object *object = FindObjectAtPosition(position);
	if (object != nullptr) {
		if (ignoreDoors && object->isDoor()) {
			return true;
		}
		if (object->_oSolidFlag) {
			return false;
		}
	}

	return !IsTileSolid(position);
}

bool IsTileOccupied(Point position)
{
	if (!InDungeonBounds(position)) {
		return true; // OOB positions are considered occupied.
	}

	if (IsTileSolid(position)) {
		return true;
	}
	if (dMonster[position.x][position.y] != 0) {
		return true;
	}
	if (dPlayer[position.x][position.y] != 0) {
		return true;
	}
	if (IsObjectAtPosition(position)) {
		return true;
	}

	return false;
}

#ifdef OPENFPGAOS

int FindPath(tl::function_ref<bool(Point)> posOk, Point startPosition, Point destinationPosition, int8_t path[MaxPathLength])
{
	if (++SearchNumber >= (1U << (32 - SearchShift))) {
		std::memset(TileInfo, 0, sizeof(TileInfo));
		SearchNumber = 1;
	}
	NumNodes = FirstNode;
	NumSteps = 0;
	FrontierHead = FrontierTail = NoNode;
	const uint16_t start = AddNode(NoNode, startPosition, 0, destinationPosition);
	if (InDungeonBounds(startPosition))
		TileInfo[startPosition.x][startPosition.y] = SearchNumber << SearchShift | start;

	uint16_t index;
	while ((index = NextFromFrontier()) != NoNode) {
		if (Nodes[index].position() == destinationPosition) {
			int8_t steps[MaxPathLength];
			size_t length = 0;
			for (; Nodes[index].parent != NoNode; index = Nodes[index].parent) {
				if (length == MaxPathLength)
					return 0;
				steps[length++] = GetPathDirection(Nodes[Nodes[index].parent].position(), Nodes[index].position());
			}
			if (length == MaxPathLength)
				return 0;
			for (size_t i = 0; i < length; ++i)
				path[i] = steps[length - i - 1];
			return static_cast<int>(length);
		}
		if (!VisitNeighbours(posOk, index, destinationPosition))
			return 0; // out of nodes
	}
	return 0; // no path
}

#else

int FindPath(tl::function_ref<bool(Point)> posOk, Point startPosition, Point destinationPosition, int8_t path[MaxPathLength])
{
	/**
	 * for reconstructing the path after the A* search is done. The longest
	 * possible path is actually 24 steps, even though we can fit 25
	 */
	static int8_t pnodeVals[MaxPathLength];

	// clear all nodes, create root nodes for the visited/frontier linked lists
	gdwCurNodes = 0;
	Path2Nodes = &PathNodes[NewStep()];
	VisitedNodes = &PathNodes[NewStep()];
	gdwCurPathStep = 0;
	const uint16_t pathStartIndex = NewStep();
	PathNode &pathStart = PathNodes[pathStartIndex];
	pathStart.x = static_cast<int16_t>(startPosition.x);
	pathStart.y = static_cast<int16_t>(startPosition.y);
	pathStart.f = pathStart.h + pathStart.g;
	pathStart.h = GetHeuristicCost(startPosition, destinationPosition);
	pathStart.g = 0;
	Path2Nodes->nextNodeIndex = pathStartIndex;
	// A* search until we find (dx,dy) or fail
	uint16_t nextNodeIndex;
	while ((nextNodeIndex = GetNextPath()) != PathNode::InvalidIndex) {
		// reached the end, success!
		if (PathNodes[nextNodeIndex].position() == destinationPosition) {
			const PathNode *current = &PathNodes[nextNodeIndex];
			size_t pathLength = 0;
			while (current->parentIndex != PathNode::InvalidIndex) {
				if (pathLength >= MaxPathLength)
					break;
				pnodeVals[pathLength++] = GetPathDirection(PathNodes[current->parentIndex].position(), current->position());
				current = &PathNodes[current->parentIndex];
			}
			if (pathLength != MaxPathLength) {
				size_t i;
				for (i = 0; i < pathLength; i++)
					path[i] = pnodeVals[pathLength - i - 1];
				return static_cast<int>(i);
			}
			return 0;
		}
		// ran out of nodes, abort!
		if (!GetPath(posOk, nextNodeIndex, destinationPosition))
			return 0;
	}
	// frontier is empty, no path!
	return 0;
}

#endif // OPENFPGAOS

bool path_solid_pieces(Point startPosition, Point destinationPosition)
{
	// These checks are written as if working backwards from the destination to the source, given
	// both tiles are expected to be adjacent this doesn't matter beyond being a bit confusing
	bool rv = true;
	switch (GetPathDirection(startPosition, destinationPosition)) {
	case 5: // Stepping north
		rv = IsTileNotSolid(destinationPosition + Direction::SouthWest) && IsTileNotSolid(destinationPosition + Direction::SouthEast);
		break;
	case 6: // Stepping east
		rv = IsTileNotSolid(destinationPosition + Direction::SouthWest) && IsTileNotSolid(destinationPosition + Direction::NorthWest);
		break;
	case 7: // Stepping south
		rv = IsTileNotSolid(destinationPosition + Direction::NorthEast) && IsTileNotSolid(destinationPosition + Direction::NorthWest);
		break;
	case 8: // Stepping west
		rv = IsTileNotSolid(destinationPosition + Direction::SouthEast) && IsTileNotSolid(destinationPosition + Direction::NorthEast);
		break;
	}
	return rv;
}

std::optional<Point> FindClosestValidPosition(tl::function_ref<bool(Point)> posOk, Point startingPosition, unsigned int minimumRadius, unsigned int maximumRadius)
{
	return Crawl(minimumRadius, maximumRadius, [&](Displacement displacement) -> std::optional<Point> {
		Point candidatePosition = startingPosition + displacement;
		if (posOk(candidatePosition))
			return candidatePosition;
		return {};
	});
}

#ifdef BUILD_TESTING
int TestPathGetHeuristicCost(Point startPosition, Point destinationPosition)
{
	return GetHeuristicCost(startPosition, destinationPosition);
}
#endif

} // namespace devilution
