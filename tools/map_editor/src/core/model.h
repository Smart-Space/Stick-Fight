#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace sf::maped {

// 与模拟层 src/sim/types.h 保持一致：下面的宽高是允许的最大值。
constexpr int kMapMaxW = 40;
constexpr int kMapMaxH = 22;
constexpr int kMapMinW = 1;
constexpr int kMapMinH = 1;
constexpr int kTileSize = 32;
constexpr int kMaxMapPixelW = kMapMaxW * kTileSize;
constexpr int kMaxMapPixelH = kMapMaxH * kTileSize;

constexpr int kMaxMapEntities = 32;
constexpr int kMaxUndo = 100;
constexpr double kDragSnap = 4.0;

constexpr double kDefaultSpringPower = 620.0;
constexpr double kDefaultSpringH = 10.0;
constexpr int kDefaultSpikeDamage = 15;
constexpr double kDefaultSpikeH = 10.0;
constexpr double kDefaultPlatformW = 3.0 * kTileSize;
constexpr double kDefaultPlatformH = 14.0;
constexpr double kDefaultPlatformSpeed = 60.0;
constexpr double kDefaultRotatingBoardW = 3.0 * kTileSize;
constexpr double kDefaultRotatingBoardH = 14.0;
constexpr double kDefaultRotatingBoardSpeed = 60.0;
constexpr double kDefaultAccelLaneLength = 3.0 * kTileSize;
constexpr double kDefaultAccelLaneThickness = 16.0;
constexpr double kDefaultAccelPower = 5200.0;
constexpr double kDefaultAccelMaxSpeed = 520.0;
constexpr double kDefaultSpecialThickness = 10.0;
constexpr double kDefaultWormholeW = kTileSize;
constexpr double kDefaultWormholeH = 16.0;
constexpr double kAttachTolerance = 6.0;

constexpr int kDefaultSolidGid = 1;
constexpr int kDefaultOneWayGid = 2;

using Json = nlohmann::ordered_json;

class MapError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

enum class ObjectKind {
    Unknown,
    Spawn,
    Spring,
    Spike,
    AccelLane,
    Wormhole,
    MovingPlatform,
    RotatingBoard,
};

enum class Facing { Up, Down, Left, Right };
enum class Axis { Horizontal, Vertical };
enum class LayerKind { Other, Solid, OneWay };
enum class TileKind { Erase, Solid, OneWay };

struct Vec2 {
    double x = 0.0;
    double y = 0.0;
};

struct RotatingBoardGeometry {
    Vec2 pivot;
    Vec2 center;
    std::array<Vec2, 4> corners;
    Vec2 normal;
};

std::string PathToUtf8(const std::filesystem::path& path);

// 小写并去掉非字母数字，等价于 C++ CompactKey。
std::string CompactKey(std::string_view text);

bool IsSpecialKind(ObjectKind kind);
bool IsKinematicKind(ObjectKind kind);

std::optional<Facing> NormalizeFacing(std::string_view value);
std::optional<Axis> NormalizeOrientation(std::string_view value);
std::optional<std::string> NormalizeRotationDirection(std::string_view value);
const char* FacingToEnglish(Facing facing);
const char* FacingToChinese(Facing facing);

Axis LegacyOrientationAxis(const Json& obj);
bool FacingAxisVertical(ObjectKind kind, Facing facing);
Facing DefaultFacingForAxis(ObjectKind kind, Axis axis);
Facing CoerceFacing(ObjectKind kind, std::string_view value, Facing fallback = Facing::Up);
bool ObjectVerticalAxis(const Json& obj, ObjectKind kind);
Vec2 DefaultDirectionTiled(ObjectKind kind, std::string_view orientation);
Vec2 ObjectDirectionTiled(const Json& obj, ObjectKind kind);
Facing MovingPlatformFacing(const Json& obj);
Facing ObjectFacing(const Json& obj, ObjectKind kind);

double FiniteNumber(double value, double fallback = 0.0);
std::string FormatNumber(double value, double fallback = 0.0);

const Json* FindProperty(const Json& obj, std::string_view name_key);
Json* FindProperty(Json& obj, std::string_view name_key);
const Json* FindPropertyAny(const Json& obj, std::initializer_list<std::string_view> names);
double JsonNumber(const Json& value, double fallback = 0.0);
double PropertyNumber(const Json& obj, std::string_view name_key, double fallback);
double PropertyNumberAny(const Json& obj, std::initializer_list<std::string_view> names, double fallback);
std::string PropertyString(const Json& obj, std::string_view name_key, std::string_view fallback = "");
void SetProperty(Json& obj, std::string_view name, std::string_view prop_type, Json value);
void RemoveProperties(Json& obj, std::initializer_list<std::string_view> name_keys);

LayerKind ClassifyLayer(const Json& layer);
int ParseSpawnIndex(const Json& obj);
ObjectKind ClassifyObject(const Json& obj);

int WormholePairId(const Json& obj);
void SetWormholePairId(Json& obj, int pair_id);

struct Pivot {
    double x = 0.0;
    double y = 0.0;
};
Pivot RotatingBoardPivot(const Json& obj);
double RotatingBoardAngle(const Json& obj);
double RotatingBoardSpeed(const Json& obj);
std::string RotatingBoardDirection(const Json& obj);
RotatingBoardGeometry ComputeRotatingBoardGeometry(const Json& obj);
bool PointInPolygon(double x, double y, const std::array<Vec2, 4>& points);

// 校验 1..40 × 1..22 的地图尺寸（文本形式，供对话框使用）。
std::pair<int, int> ValidateMapSizeText(std::string_view width_text, std::string_view height_text);

class MapDocument;

int FindBoundPlatform(const MapDocument& doc, const Json& obj);

class MapDocument {
public:
    explicit MapDocument(Json doc, std::optional<std::filesystem::path> path = std::nullopt);
    static MapDocument New(int width = kMapMaxW, int height = kMapMaxH);
    static MapDocument Load(const std::filesystem::path& path);

    const Json& Doc() const { return doc_; }
    Json& Doc() { return doc_; }
    int Width() const { return width_; }
    int Height() const { return height_; }
    int PixelWidth() const { return width_ * kTileSize; }
    int PixelHeight() const { return height_ * kTileSize; }
    bool HasPath() const { return has_path_; }
    const std::filesystem::path& Path() const { return path_; }
    int SolidGid() const { return solid_gid_; }
    int OneWayGid() const { return one_way_gid_; }

    void Save(const std::optional<std::filesystem::path>& target = std::nullopt);
    void ValidateExistingData();

    int GetTile(bool one_way, int col, int trow) const;
    bool SetTile(bool one_way, int col, int trow, TileKind kind);
    bool SetSize(int width, int height);

    int ObjectCount() const;
    const Json& ObjectAt(int index) const;
    Json& ObjectAt(int index);
    const Json& Objects() const;
    Json& Objects();

    int WormholePartner(int index) const;
    int CountEntities() const;

    int AllocObjectId();
    int AddSpawn(int col, int trow, int index);
    int AddSpring(int col, int trow, Facing orientation = Facing::Up);
    int AddSpike(int col, int trow, Facing orientation = Facing::Up);
    int AddAccelLane(int col, int trow, Facing orientation = Facing::Up);
    int AddWormhole(int col, int trow, Facing orientation = Facing::Up, std::optional<int> pair_id = std::nullopt);
    std::pair<int, int> AddWormholePair(int col1, int trow1, int col2, int trow2,
                                        std::string_view orientation = "up");
    int AddMovingPlatform(int col, int trow, Facing orientation = Facing::Up);
    int AddRotatingBoard(int col, int trow, Facing orientation = Facing::Up);

    bool DeleteObject(int index);
    void DeleteObjects(std::vector<int> indices);
    std::vector<int> DuplicateObject(int index);

private:
    Json MakeTileLayer(const std::string& name);
    Json MakeObjectLayer(const std::string& name);
    int AllocateLayerIdForNew();
    int ComputeNextLayerId() const;
    int ComputeNextObjectId() const;
    void PrepareLayers();
    void ValidateHeader();
    void NormalizeWormholes();
    int NextWormholePairId() const;
    int NewRectObject(const std::string& name, double x, double y, double width, double height);
    bool ValidateCell(int col, int trow, const char* message) const;
    std::pair<double, double> ClampObjectPos(double x, double y, double w, double h) const;
    std::pair<double, double> DuplicateOffset(const Json& source) const;

    Json doc_;
    std::filesystem::path path_;
    bool has_path_ = false;
    int width_ = 0;
    int height_ = 0;
    int solid_layer_index_ = -1;
    int one_way_layer_index_ = -1;
    int object_layer_index_ = -1;
    int solid_gid_ = kDefaultSolidGid;
    int one_way_gid_ = kDefaultOneWayGid;
    int next_layer_id_ = 1;
    int next_object_id_ = 1;
};

} // namespace sf::maped
