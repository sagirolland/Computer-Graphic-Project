#if !defined(MODEL_HEADER)
#define MODEL_HEADER

#include "math.h"

typedef struct ObjTriangle
{
    Vec3i corners[3]; // each is {v, vt, vn}
} ObjTriangle;
typedef enum
{
    SHADING_FLAT = 0,
    SHADING_GOURAUD,
    SHADING_PHONG
} ShadingMode;

// How the model's material varies over its surface (non-uniform materials)
typedef enum
{
    MATERIAL_UNIFORM = 0, // one material everywhere ('material')
    MATERIAL_HEIGHT,      // blend 'material' (bottom) -> HeightTopMaterial() (top) by model-space height
    MATERIAL_RINGS,       // horizontal rings (model-space height) alternating 'material' / HeightTopMaterial()
    MATERIAL_MODE_COUNT
} MaterialMode;

typedef struct Material
{
    Vec3 ambient;
    Vec3 diffuse;
    Vec3 specular;
    Vec3 emission;
    float shininess;
    float ambientFactor;
    float diffuseFactor;
    float specularFactor;
} Material;

typedef struct Model
{
    // Model geometry data
    int vertexCount;
    Vec3 *vertices;
    Vec3 *normals;
    // DONE(student): Add more vertex attributes
    Vec2 *texturecoords;
    ObjTriangle *triangles;
    Material material;
    MaterialMode materialMode; // MATERIAL_UNIFORM = only 'material' is used
    ShadingMode shadingMode;
    // Model transformation data
    Vec3 position;
    bool hidden;
    // DONE(student)
    Mat4 Rx;
    Mat4 Ry;
    Mat4 Rz;
    Vec3 scale;

    // Per-model debug drawing toggles
    bool showBoundingBox;
    bool showFaceNormals;
    bool showVertexNormals;

    // GPU handles (HW3)
    unsigned int gpuVertexBufferId;
    unsigned int gpuNormalBufferId;
    unsigned int gpuVertexArrayId;
} Model;
Material DefaultMaterial(void);
Material HeightTopMaterial(void);
static void GenerateFlatNormals(Model *model);
Model LoadModelFromObjFile(const char *filename);
void FreeModel(Model *model);

#endif // MODEL_HEADER

// Model Implementation
#if defined(MODEL_IMPLEMENTATION)
#if !defined(MODEL_IMPLEMENTED)
#define MODEL_IMPLEMENTED

#include "stb_ds.h" // For dynamic arrays

//
// Provided helper functions
//

Material DefaultMaterial(void)
{
    return (Material){
        .ambient = {1.f, 1.f, 1.f},
        .diffuse = {1.f, 1.f, 1.f},
        .specular = {1.f, 1.f, 1.f},
        .emission = {0.f, 0.f, 0.f},
        .shininess = 32.f,
        .ambientFactor = 0.5f,
        .diffuseFactor = 0.5f,
        .specularFactor = 0.5f};
}

// The fixed very shiny white (not editable): the "top" of the height gradient, and every other ring in rings mode
Material HeightTopMaterial(void)
{
    return (Material){
        .ambient = {1.f, 1.f, 1.f},
        .diffuse = {1.f, 1.f, 1.f},
        .specular = {1.f, 1.f, 1.f},
        .emission = {0.f, 0.f, 0.f},
        .shininess = 128.f,      // the maximum: small, sharp highlights
        .ambientFactor = 0.3f,
        .diffuseFactor = 0.8f,
        .specularFactor = 1.f};  // full-strength highlights
}

static int ParseNextInt(const char *str, int *start, int len)
{
    int sign = 1;
    int result = 0;

    int i = *start;
    for (; i < len; ++i)
    {
        if (str[i] == '-')
        {
            sign = -1;
            break;
        }
        else if (str[i] >= '0' && str[i] <= '9')
        {
            break;
        }
        else if (str[i] == EOF || str[i] == '\n')
        {
            return 0;
        }
    }

    for (; i < len; ++i)
    {
        if (str[i] < '0' || str[i] > '9')
            break;

        result *= 10;
        result += (int)(str[i] - '0');
    }

    result *= sign;
    *start = i;

    return result;
}

static float ParseNextFloat(const char *str, int *start, int len)
{
    bool parse_before_dot = true;
    int sign = 1;

    int i = *start;
    for (; i < len; ++i)
    {
        if (str[i] == '.')
        {
            ++i;
            parse_before_dot = false;
            break;
        }
        else if (str[i] == '-')
        {
            ++i;
            sign = -1;
            break;
        }
        else if (str[i] >= '0' && str[i] <= '9')
        {
            break;
        }
        else if (str[i] == EOF || str[i] == '\n')
        {
            return 0.f;
        }
    }

    int before_dot = 0;
    int after_dot = 0;
    int fraction_digits = 0;

    if (parse_before_dot)
    {
        for (; i < len; ++i)
        {
            if (str[i] < '0' || str[i] > '9')
                break;

            before_dot *= 10;
            before_dot += (int)(str[i] - '0');
        }
    }
    if (str[i] == '.')
    {
        ++i;
        for (; i < len; ++i)
        {
            if (str[i] < '0' || str[i] > '9')
                break;

            after_dot *= 10;
            after_dot += (int)(str[i] - '0');
            fraction_digits++;
        }
    }

    float result = (float)before_dot + (float)after_dot / pow(10, fraction_digits);

    result *= (float)sign;
    *start = i;

    return result;
}

static Vec2 ParseNextVec2(const char *str, int *start, int len)
{
    Vec2 v;
    int i = *start;
    v.x = ParseNextFloat(str, &i, len);
    v.y = ParseNextFloat(str, &i, len);
    *start = i;
    return v;
}

static Vec3 ParseNextVec3(const char *str, int *start, int len)
{
    Vec3 v;
    int i = *start;
    v.x = ParseNextFloat(str, &i, len);
    v.y = ParseNextFloat(str, &i, len);
    v.z = ParseNextFloat(str, &i, len);
    *start = i;
    return v;
}

static int ParseObjIndex(const char *str, int *start, int len)
{
    int i = *start;
    int sign = 1;
    int result = 0;

    if (i < len && str[i] == '-')
    {
        sign = -1;
        ++i;
    }
    while (i < len && str[i] >= '0' && str[i] <= '9')
    {
        result = result * 10 + (str[i] - '0');
        ++i;
    }

    *start = i;
    return sign * result;
}

static Vec3i ParseNextCorner(const char *str, int *start, int len)
{
    Vec3i corner = {0};
    int i = *start;

    while (i < len && (str[i] == ' ' || str[i] == '\t'))
        ++i;

    for (int field = 0; field < 3; ++field)
    {
        corner.values[field] = ParseObjIndex(str, &i, len);

        if (i < len && str[i] == '/')
            ++i; // move on to the next field
        else
            break; // ' ', '\r', '\n' or end: corner is done
    }

    *start = i;
    return corner;
}

static ObjTriangle ParseNextTriangle(const char *str, int *start, int len)
{
    ObjTriangle triangle = {0};
    int i = *start;

    for (int c = 0; c < 3; ++c)
    {
        triangle.corners[c] = ParseNextCorner(str, &i, len);
    }

    *start = i;
    return triangle;
}

static void GenerateFlatNormals(Model *model)
{
    arrsetlen(model->normals, arrlen(model->triangles));

    for (int i = 0; i < arrlen(model->triangles); ++i)
    {        bool valid = true;

        for (int c = 0; c < 3; ++c)
        {
            int index = model->triangles[i].corners[c].values[0];
           
            if (index < 1 || index > model->vertexCount)
            {
                valid = false;
                break;
            }
        }
        if (!valid)
        {
            model->normals[i] = (Vec3){0.f, 0.f, 0.f};

            for (int c = 0; c < 3; ++c)
                model->triangles[i].corners[c].values[2] = i + 1;
            continue;
        }
        Vec3 v0 = model->vertices[model->triangles[i].corners[0].values[0] - 1];
        Vec3 v1 = model->vertices[model->triangles[i].corners[1].values[0] - 1];
        Vec3 v2 = model->vertices[model->triangles[i].corners[2].values[0] - 1];
        Vec3 e1 = V3Sub(v1, v0);
        Vec3 e2 = V3Sub(v2, v0);

        Vec3 cross = V3Cross(e1, e2);
        float lengthSquared = V3Dot(cross, cross);
        if (lengthSquared < EPSILON * EPSILON)
        {
            model->normals[i] = (Vec3){0.f, 0.f, 0.f};
        }
        else
        {
            model->normals[i] = V3Normalize(cross);
        }

        model->triangles[i].corners[0].values[2] = i + 1;
        model->triangles[i].corners[1].values[2] = i + 1;
        model->triangles[i].corners[2].values[2] = i + 1;
    }
}

// Helper functions end

Model LoadModelFromObjFile(const char *filename)
{
    Model model = {};
    model.material = DefaultMaterial();
    model.materialMode = MATERIAL_UNIFORM;
    model.shadingMode = SHADING_PHONG;
    int dataSize = -1;
    const char *data = (char *)LoadFileData(filename, &dataSize);

    int lineIndex = 0;
    for (int i = 0; i < dataSize; ++i)
    {
        // Skip whitespace
        while ((data[i] == ' ' || data[i] == '\t' || data[i] == '\r') && (i < dataSize))
            ++i;

        switch (data[i])
        {
        case '#':
        {
            // OBJ comment, ignore line
        }
        break;

        case 'v':
        {
            ++i;
            if (data[i] == ' ')
            {
                Vec3 v = ParseNextVec3(data, &i, dataSize);
                arrput(model.vertices, v);
            }
            else if (data[i] == 'n')
            {
                // DONE(student)
                i++;
                Vec3 vn = ParseNextVec3(data, &i, dataSize);
                arrput(model.normals, vn);
            }
            else if (data[i] == 't')
            {
                // DONE(student)
                i++;
                Vec2 vt = ParseNextVec2(data, &i, dataSize);
                arrput(model.texturecoords, vt);
            }
            else
            {
                TraceLog(LOG_WARNING, "%s:%d: OBJ Loader: Unhandled character '%c' when parsing a vertex, skipping the rest of the line", filename, lineIndex, data[i]);
            }
        }
        break;

        case 'f':
        {
            ++i; // skip f
            // DONE(student): No need for arbitrary polygons, only triangles are fine
            ObjTriangle new_triangle = ParseNextTriangle(data, &i, dataSize);
            arrput(model.triangles, new_triangle);
        }
        break;

        default:
        {
            TraceLog(LOG_WARNING, "%s:%d: OBJ Loader: Unhandled character '%c' when parsing a line, skipping the rest of the line", filename, lineIndex, data[i]);
        }
        break;
        }

        // Ignore the rest of the line
        while ((data[i] != '\n') && (i < dataSize))
            ++i;

        lineIndex += 1;
    }
    if (arrlen(model.normals) == 0)
    {
        model.vertexCount = arrlen(model.vertices);
        GenerateFlatNormals(&model);
        printf("Vertices: %td\n", arrlen(model.vertices));
        printf("Normals: %td\n", arrlen(model.normals));
        printf("Triangles: %td\n", arrlen(model.triangles));
    }
    UnloadFileData((unsigned char *)data);

    return model;
}

void FreeModel(Model *model)
{
    arrfree(model->vertices);
    arrfree(model->normals);
    arrfree(model->texturecoords);
    arrfree(model->triangles);
}

#endif // MODEL_IMPLEMENTED
#endif // MODEL_IMPLEMENTATION