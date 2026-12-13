#if !defined(RENDERER_HEADER)
#define RENDERER_HEADER

#include "scene.h"
#include "math.h"
#include <float.h>

typedef enum
{
    RENDERING_METHOD_SOFTWARE = 0,   // HW1-2
    RENDERING_METHOD_OPENGL = 1,     // HW3
    RENDERING_METHOD_RAYTRACING = 2, // HW4

    RENDERING_METHOD_COUNT,
} RenderingMethod;

// RenderSettings is pointed by the renderer and not stored on it directly,
// so we can share it between different renderers.
typedef struct RenderSettings
{
    int width, height;
    bool showDebugLayer;
    Vec4 tint;
    int problemX, problemY;
    RenderingMethod renderingMethod;
    bool showCameraWidgets;
    // Fog (linear, by distance from the camera)
    bool fogEnabled;
    bool fogAsBackground; // paint the background with the fog color instead of the tint
    Vec3 fogColor;
    float fogNear, fogFar; // no fog closer than fogNear, full fog color beyond fogFar
    int ssaa; // super sampling factor: 1 = off, 2/3/4 = render at NxN samples per pixel
} RenderSettings;

typedef struct Renderer
{
    RenderSettings *settings;
    Vec4 *pixels; // final image, screen size (width x height) - what gets shown
    // Everything is drawn into the sample buffers (width*N x height*N), then Downsample()
    // averages each NxN block into 'pixels'. With N = 1 they're the same size as the screen.
    Vec4 *samplePixels;
    float *depthBuffer; // one depth per sample
    int sampleWidth, sampleHeight;
} Renderer;
typedef struct RasterVertex
{
    Vec2 screenPosition;
    float depth;
    float invW;
} RasterVertex;

void RenderScene(Scene *scene, Renderer *renderer, double time);

#endif // RENDERER_HEADER

// Renderer Implementation
#if defined(RENDERER_IMPLEMENTATION)
#if !defined(RENDERER_IMPLEMENTED)
#define RENDERER_IMPLEMENTED

#include "stb_ds.h" // For dynamic arrays

//-----------------Mapping, Projection and Math Functions--------------------------------------------

Vec3 modelToScreen(Vec3 v_model, Mat4 fromModelToWorld, Mat4 fromWorldToCamera, Mat4 fromCameraToScreen)
{
    Vec3 v_screen = M4MulV3(fromCameraToScreen, M4MulV3(fromWorldToCamera, M4MulV3(fromModelToWorld, v_model)));
    return v_screen;
}

Vec3 worldToScreen(Vec3 v_world, Mat4 fromWorldToCamera, Mat4 fromCameraToScreen)
{
    Vec3 v_screen = M4MulV3(fromCameraToScreen, M4MulV3(fromWorldToCamera, v_world));
    return v_screen;
}

// SSAA factor N (1 = off), always kept in 1..4
static int SsaaFactor(RenderSettings *settings)
{
    return CLAMP(settings->ssaa, 1, 4);
}

// Fixed pixel scale: 1 unit of the (aspect-1) projection = 450 screen pixels, whatever the window size
// (HW1: "the distance between two projected points should stay constant regardless of the window size").
#define PIXELS_PER_UNIT 450.f

// How much wider/taller the window is than the 900x900 square the fixed scale covers.
// The projection is divided by these (ViewStretchMatrix) and mapToScreenRange multiplies them back,
// so on-screen sizes stay the same, but the unit cube's x/y walls now land exactly on the window edges.
static void ViewStretch(RenderSettings *settings, float *ax, float *ay)
{
    *ax = MAX(settings->width * 0.5f / PIXELS_PER_UNIT, EPSILON);
    *ay = MAX(settings->height * 0.5f / PIXELS_PER_UNIT, EPSILON);
}

static Mat4 ViewStretchMatrix(RenderSettings *settings)
{
    float ax, ay;
    ViewStretch(settings, &ax, &ay);
    return M4Diag(1.f / ax, 1.f / ay, 1.f, 1.f);
}

// The pixel rectangle (in the sample buffer) that the unit cube's x/y walls (-1..1) map to.
// With the view stretch, that's exactly the whole window / buffer. Inclusive pixel ranges.
static void CubePixelRect(RenderSettings *settings, int bufferWidth, int bufferHeight, int *minX, int *maxX, int *minY, int *maxY)
{
    (void)settings;
    *minX = 0;
    *maxX = bufferWidth - 1;
    *minY = 0;
    *maxY = bufferHeight - 1;
}

// Maps the unit cube's x/y (-1..1) to the sample buffer (0..width*N, 0..height*N).
// = center + v * PIXELS_PER_UNIT * stretch * N, and PIXELS_PER_UNIT * stretch = half the window size.
Vec2 mapToScreenRange(Vec3 v_screen, Mat4 fromCameraToScreen, Camera *camera, RenderSettings *settings)
{
    (void)fromCameraToScreen;
    (void)camera;
    int n = SsaaFactor(settings);
    float halfW = settings->width * n * 0.5f;
    float halfH = settings->height * n * 0.5f;
    Vec2 v_mapped = {halfW + v_screen.x * halfW,
                     halfH + v_screen.y * halfH};
    return v_mapped;
}

Mat4 getM4Orthographic(Camera *camera)
{
    float zFar = camera->zBounds.x;
    float zNear = camera->zBounds.y;
    float left = camera->xBounds.x;
    float right = camera->xBounds.y;
    float bottom = camera->yBounds.x;
    float top = camera->yBounds.y;
    return M4Orthographic(left, right, bottom, top, zNear, zFar);
}

Mat4 getM4Perspective(Camera *camera)
{
    float zFar = camera->zBounds.x;
    float zNear = camera->zBounds.y;
    return M4Perspective(camera->fov, 1.f, zNear, zFar); // aspect = 1: fixed pixel scale handles the window shape
}

static Vec4 modelToClip(Vec3 v_model, Mat4 fromModelToWorld, Mat4 fromWorldToCamera, Mat4 fromCameraToScreen)
{
    Vec4 v = {v_model.x, v_model.y, v_model.z, 1.f};

    v = M4MulV4(fromModelToWorld, v);
    v = M4MulV4(fromWorldToCamera, v);
    v = M4MulV4(fromCameraToScreen, v);

    return v;
}

static bool ModelToRasterVertex(Vec3 vertex, Mat4 fromModelToWorld, Mat4 fromWorldToCamera, Mat4 fromCameraToScreen, Camera *camera, RenderSettings *settings, RasterVertex *out)
{
    Vec4 clip = modelToClip(vertex, fromModelToWorld, fromWorldToCamera, fromCameraToScreen);

    // מניעת חלוקה באפס או במספר קרוב לאפס
    if (!isfinite(clip.w) || ABS(clip.w) < EPSILON)
        return false;

    out->invW = 1.0f / clip.w;

    Vec3 ndc = {clip.x * out->invW, clip.y * out->invW, clip.z * out->invW};

    out->screenPosition = mapToScreenRange(ndc, fromCameraToScreen, camera, settings);

    out->depth = ndc.z;

    return true;
}

bool CameraBehind(Vec3 v_world, Mat4 fromWorldToCamera, float zNear)
{
    Vec3 v_camera = M4MulV3(fromWorldToCamera, v_world);
    if (v_camera.z >= -zNear)
        return true;
    return false;
}

bool TriangleBehindCamera(Vec3 v1_model, Vec3 v2_model, Vec3 v3_model, Mat4 fromModelToWorld, Mat4 fromWorldToCamera, float zNear)
{
    Vec3 v1_world = M4MulV3(fromModelToWorld, v1_model);
    Vec3 v2_world = M4MulV3(fromModelToWorld, v2_model);
    Vec3 v3_world = M4MulV3(fromModelToWorld, v3_model);
    if (CameraBehind(v1_world, fromWorldToCamera, zNear))
        return true;
    if (CameraBehind(v2_world, fromWorldToCamera, zNear))
        return true;
    if (CameraBehind(v3_world, fromWorldToCamera, zNear))
        return true;
    return false;
}

float LineLinearInterpolate(Vec2 p1, float t1, Vec2 p2, float t2, Vec2 p)
{
    if (t1 == t2)
        return t1;
    Vec2 d = V2Sub(p2, p1);
    float lengthSquared = V2Dot(d, d);
    if (lengthSquared == 0.0f)
        return t1;
    float u = V2Dot(V2Sub(p, p1), d) / lengthSquared;
    return (1.0f - u) * t1 + u * t2;
}

float TriangleBarycentric(Vec2 p1, float t1, Vec2 p2, float t2, Vec2 p3, float t3, Vec2 p)
{
    float area = V2Cross(V2Sub(p2, p1), V2Sub(p3, p1));
    if (fabsf(area) < EPSILON)
        return t1;
    float alpha = V2Cross(V2Sub(p2, p), V2Sub(p3, p)) / area;
    float beta = V2Cross(V2Sub(p3, p), V2Sub(p1, p)) / area;
    float gamma = 1.0f - alpha - beta;
    return alpha * t1 + beta * t2 + gamma * t3;
}

static bool TriangleDepthAt(Vec2 p1, float z1, Vec2 p2, float z2, Vec2 p3, float z3, Vec2 p, float *depth)
{
    float area = V2Cross(V2Sub(p2, p1), V2Sub(p3, p1));
    if (fabsf(area) < 1e-6f)
        return false;
    float alpha = V2Cross(V2Sub(p2, p), V2Sub(p3, p)) / area;
    float beta = V2Cross(V2Sub(p3, p), V2Sub(p1, p)) / area;
    float gamma = 1.0f - alpha - beta;
    const float epsilon = 1e-6f;
    if (alpha < -epsilon || beta < -epsilon || gamma < -epsilon)
        return false;
    *depth = alpha * z1 + beta * z2 + gamma * z3;
    return true;
}

static bool TriangleContainsPoint(Vec2 p1, Vec2 p2, Vec2 p3, Vec2 p)
{
    float area = V2Cross(V2Sub(p2, p1), V2Sub(p3, p1));
    if (fabsf(area) < EPSILON)
        return false;
    float alpha = V2Cross(V2Sub(p2, p), V2Sub(p3, p)) / area;
    float beta = V2Cross(V2Sub(p3, p), V2Sub(p1, p)) / area;
    float gamma = 1.f - alpha - beta;
    return alpha >= -EPSILON && beta >= -EPSILON && gamma >= -EPSILON;
}

static bool TriangleBarycentricWeights(Vec2 p1, Vec2 p2, Vec2 p3, Vec2 p, float *alpha, float *beta, float *gamma)
{
    float area = V2Cross(V2Sub(p2, p1), V2Sub(p3, p1));

    if (fabsf(area) < EPSILON)
        return false;

    *alpha = V2Cross(V2Sub(p2, p), V2Sub(p3, p)) / area;
    *beta = V2Cross(V2Sub(p3, p), V2Sub(p1, p)) / area;
    *gamma = 1.f - *alpha - *beta;

    if (*alpha < -EPSILON ||
        *beta < -EPSILON ||
        *gamma < -EPSILON)
        return false;

    return true;
}

static void PhongShadingCalculation(Scene *scene, Model *model, int triangleIndex, Vec3 *color)
{
    // DO(student): Implement Phong shading calculation
    // Use the model's material properties and the scene's lights to compute the color at the triangle's center
    // Store the result in the provided color pointer
    // Note: You may need to calculate the triangle's center and normal for this calculation
}

bool PhongShadingEnabled(Scene *scene)
{
    for (int i = 0; i < arrlen(scene->models); i++)
    {
        if (scene->models[i].showFaceNormals || scene->models[i].showVertexNormals)
            return false;
    }
    return true;
}

//-------------------Drawing Functions---------------------------------------------------------------------

static void PutPixel(Renderer *renderer, int x, int y, Vec4 color)
{
    if (x < 0 || y < 0 || x >= renderer->sampleWidth || y >= renderer->sampleHeight)
        return;
    renderer->samplePixels[y * renderer->sampleWidth + x] = color;
}

static void LineDrawDepth(Renderer *renderer, Vec2 p1, float z1, Vec2 p2, float z2, Vec4 color)
{
    int x0 = (int)roundf(p1.x);
    int y0 = (int)roundf(p1.y);
    int x1 = (int)roundf(p2.x);
    int y1 = (int)roundf(p2.y);

    int dx = abs(x1 - x0);
    int dy = abs(y1 - y0);

    int sx = x0 < x1 ? 1 : -1;
    int sy = y0 < y1 ? 1 : -1;

    int err = dx - dy;

    int width = renderer->sampleWidth;
    int height = renderer->sampleHeight;

    for (;;)
    {
        if (x0 >= 0 && x0 < width && y0 >= 0 && y0 < height)
        {
            Vec2 p = {(float)x0, (float)y0};

            float depth = LineLinearInterpolate(p1, z1, p2, z2, p);

            int index = y0 * width + x0;

            if (depth <= renderer->depthBuffer[index] + EPSILON)
                PutPixel(renderer, x0, y0, color);
        }

        if (x0 == x1 && y0 == y1)
            break;

        int e2 = 2 * err;

        if (e2 > -dy)
        {
            err -= dy;
            x0 += sx;
        }

        if (e2 < dx)
        {
            err += dx;
            y0 += sy;
        }
    }
}

static Vec3 CalculateLighting(Scene *scene, Material material, Vec3 position, Vec3 normal)
{

    Vec3 diffuseLight = {0.f, 0.f, 0.f};
    Vec3 ambientLight = {0.f, 0.f, 0.f};
    Vec3 specularLight = {0.f, 0.f, 0.f};
    Camera *camera = &scene->cameras[scene->activeCameraIndex];
    Vec3 viewDir = V3Sub(camera->Position, position);
    float viewDirLengthSquared = V3Dot(viewDir, viewDir);
    bool validViewDir = viewDirLengthSquared >= EPSILON * EPSILON;

    if (validViewDir)
    {
        viewDir = V3Normalize(viewDir);
    }

    for (int i = 0; i < arrlen(scene->lights); ++i)
    {
        LightSource *light = &scene->lights[i];

        if (!light->enabled)
        {
            continue;
        }
        Vec3 lightDir;

        switch (light->type)
        {
        case LIGHT_POINT:
        {
            // Implement point light shading here
            Vec3 lightVector = V3Sub(light->position, position);

            if (V3Dot(lightVector, lightVector) < EPSILON * EPSILON)
            {
                continue;
            }
            lightDir = V3Normalize(lightVector);
            break;
        }

        case LIGHT_PARALLEL:
        {
            // Implement parallel light shading here
            lightDir = V3MulS(light->direction, -1.0f);
            if (V3Dot(lightDir, lightDir) < EPSILON * EPSILON)
            {
                continue;
            }
            lightDir = V3Normalize(lightDir);
            break;
        }
        case LIGHT_AMBIENT:
        {
            // Implement ambient light shading here
            ambientLight = V3Add(ambientLight, V3Mul(V3MulS(light->color, light->intensity * material.ambientFactor), material.ambient));
            continue;
        }
        default:
        {
            continue;
        }
        }

        float NdotL = V3Dot(normal, lightDir);

        if (NdotL <= 0.0f)
        {
            continue;
        }

        diffuseLight = V3Add(diffuseLight, V3Mul(V3MulS(light->color, NdotL * light->intensity * material.diffuseFactor), material.diffuse));
        Vec3 reflectDir = V3Sub(V3MulS(normal, 2.0f * V3Dot(normal, lightDir)), lightDir);
        float reflectDirLengthSquared = V3Dot(reflectDir, reflectDir);

        if (reflectDirLengthSquared < EPSILON * EPSILON)
        {
            continue;
        }
        if (!validViewDir)
        {
            continue;
        }
        reflectDir = V3Normalize(reflectDir);
        float RdotV = V3Dot(reflectDir, viewDir);
        float specular = powf(MAX(0.0f, RdotV), material.shininess);
        specularLight = V3Add(specularLight, V3Mul(V3MulS(light->color, specular * light->intensity * material.specularFactor), material.specular));
    }

    Vec3 finalColor = V3Add(V3Add(ambientLight, V3Add(diffuseLight, specularLight)), material.emission);
    finalColor = V3Clamp(finalColor, 0.0f, 1.0f);
    return finalColor;
}

// Linear fog: f = (distance - near) / (far - near), clamped to 0..1.
// f = 0 -> the lit color unchanged, f = 1 -> fully the fog color, in between -> a blend.
static Vec3 ApplyFog(RenderSettings *settings, Vec3 litColor, float distance)
{
    float range = settings->fogFar - settings->fogNear;
    float f = (range > EPSILON) ? (distance - settings->fogNear) / range : (distance >= settings->fogFar ? 1.f : 0.f);
    f = CLAMP(f, 0.f, 1.f);
    return V3Add(V3MulS(litColor, 1.f - f), V3MulS(settings->fogColor, f));
}

// Where a horizontal line at height y crosses the edge P->Q:
// t = how far down the edge we are (0..1), x moves by the same fraction.
static float EdgeXAtY(Vec2 p, Vec2 q, float y)
{
    float t = (y - p.y) / (q.y - p.y);
    return p.x + t * (q.x - p.x);
}

// Blend two materials: t = 0 -> a, t = 1 -> b, in between every field is mixed linearly
static Material MixMaterial(Material a, Material b, float t)
{
    Material m;
    m.ambient = V3Lerp(a.ambient, t, b.ambient);
    m.diffuse = V3Lerp(a.diffuse, t, b.diffuse);
    m.specular = V3Lerp(a.specular, t, b.specular);
    m.emission = V3Lerp(a.emission, t, b.emission);
    m.shininess = a.shininess + t * (b.shininess - a.shininess);
    m.ambientFactor = a.ambientFactor + t * (b.ambientFactor - a.ambientFactor);
    m.diffuseFactor = a.diffuseFactor + t * (b.diffuseFactor - a.diffuseFactor);
    m.specularFactor = a.specularFactor + t * (b.specularFactor - a.specularFactor);
    return m;
}

#define RING_COUNT 10            // number of (regular + shiny) ring pairs over the model's height (rings mode)
#define SHINY_RING_FRACTION 0.05f // how much of each pair is the shiny ring: 0.2 -> shiny rings 1/4 the width of regular ones

// Rings mode: the height t (0 = bottom .. 1 = top) is split into RING_COUNT equal periods.
// The bottom SHINY_RING_FRACTION of each period is a thin shiny ring (material2), the rest is the regular material.
static bool InShinyRing(float t)
{
    float period = t * RING_COUNT;
    float positionInPeriod = period - floorf(period); // 0..1 within the current period
    return positionInPeriod < SHINY_RING_FRACTION;
}

// material2 == NULL: uniform material.
// rings == false: the material at a point is MixMaterial(material, *material2, t)            (height gradient)
// rings == true:  the material at a point is material or *material2, alternating by ring of t (rings)
// t is given per vertex in blend[3] (0..1) and interpolated like any other vertex attribute.
static void RasterizeTriangle(Renderer *renderer, Scene *scene, Material material, const Material *material2, bool rings, float blend[3], ShadingMode shadingMode, RasterVertex v1, RasterVertex v2, RasterVertex v3, Vec3 normalsWorld[3], Vec3 positionsWorld[3], Vec4 color)
{
    int width = renderer->sampleWidth;
    int height = renderer->sampleHeight;

    // Scanline step 1: sort copies of the 3 screen points top -> middle -> bottom (by y).
    // v1/v2/v3 themselves stay unchanged, so the shading code below still matches them.
    Vec2 top = v1.screenPosition, mid = v2.screenPosition, bot = v3.screenPosition, tmp;
    if (mid.y < top.y) { tmp = top; top = mid; mid = tmp; }
    if (bot.y < top.y) { tmp = top; top = bot; bot = tmp; }
    if (bot.y < mid.y) { tmp = mid; mid = bot; bot = tmp; }

    // Triangle area in screen space, computed once (used for alpha/beta/gamma per pixel).
    float area = V2Cross(V2Sub(v2.screenPosition, v1.screenPosition), V2Sub(v3.screenPosition, v1.screenPosition));
    if (fabsf(area) < EPSILON)
        return; // degenerate (zero-area) triangle on screen
    float invArea = 1.0f / area;

    // The fill stops at the same boundary as the clipped lines: the unit cube's screen rectangle
    int clipMinX, clipMaxX, clipMinY, clipMaxY;
    CubePixelRect(renderer->settings, width, height, &clipMinX, &clipMaxX, &clipMinY, &clipMaxY);

    // Scanline step 2: rows whose center line (y + 0.5) lies in [top.y, bot.y).
    int firstRow = MAX(clipMinY, (int)ceilf(top.y - 0.5f));
    int lastRow = MIN(clipMaxY, (int)ceilf(bot.y - 0.5f) - 1);

    Vec3 center = V3MulS(
        V3Add(V3Add(positionsWorld[0], positionsWorld[1]), positionsWorld[2]),
        1.0f / 3.0f);
    Vec3 edge1 = V3Sub(positionsWorld[1], positionsWorld[0]);
    Vec3 edge2 = V3Sub(positionsWorld[2], positionsWorld[0]);

    Vec3 faceNormal = V3Cross(edge1, edge2);
    float normalLengthSquared = V3Dot(faceNormal, faceNormal);
    if (normalLengthSquared < EPSILON * EPSILON)
    {
        return; // Skip this triangle if the normal is too small
    }

    faceNormal = V3Normalize(faceNormal);
    Vec3 flatColor = {0};

    // Rings: a ring can be narrower than a triangle, so the ring is chosen per pixel in every shading mode.
    // Flat/Gouraud still light only once per triangle/vertex - just twice: once with each ring's material.
    bool ringsMode = rings && material2 != NULL;
    Vec3 flatColorShiny = {0};          // rings: flat color with the shiny ring material
    Vec3 gouraudColorsShiny[3] = {0};   // rings: per-vertex colors with the shiny ring material

    if (shadingMode == SHADING_FLAT)
    {
        if (ringsMode)
        {
            flatColor = CalculateLighting(scene, material, center, faceNormal);
            flatColorShiny = CalculateLighting(scene, *material2, center, faceNormal);
        }
        else
        {
            // Flat: one material for the whole triangle, at its center (average of the 3 vertex blends)
            Material centerMaterial = material2 ? MixMaterial(material, *material2, (blend[0] + blend[1] + blend[2]) / 3.f) : material;
            flatColor = CalculateLighting(scene, centerMaterial, center, faceNormal);
        }
    }
    Vec3 cameraPosition = scene->cameras[scene->activeCameraIndex].Position; // for fog distance
    Vec3 gouraudColors[3] = {0};

    if (shadingMode == SHADING_GOURAUD)
    {
        for (int i = 0; i < 3; ++i)
        {
            if (ringsMode)
            {
                gouraudColors[i] = CalculateLighting(scene, material, positionsWorld[i], normalsWorld[i]);
                gouraudColorsShiny[i] = CalculateLighting(scene, *material2, positionsWorld[i], normalsWorld[i]);
                continue;
            }
            // Gouraud: each vertex is lit with its own material
            Material vertexMaterial = material2 ? MixMaterial(material, *material2, blend[i]) : material;
            gouraudColors[i] = CalculateLighting(
                scene,
                vertexMaterial,
                positionsWorld[i],
                normalsWorld[i]);
        }

    }

    for (int y = firstRow; y <= lastRow; ++y)
    {
        float rowY = y + 0.5f; // the line through the centers of this row's pixels

        // Scanline step 3: where the row line crosses the triangle.
        // The long edge (top->bot) is crossed by every row; the short edge is
        // top->mid above the middle vertex, and mid->bot from it downward.
        float xLong = EdgeXAtY(top, bot, rowY);
        float xShort = (rowY < mid.y) ? EdgeXAtY(top, mid, rowY) : EdgeXAtY(mid, bot, rowY);
        float xLeft = MIN(xLong, xShort);
        float xRight = MAX(xLong, xShort);

        // Scanline step 4: pixels whose center (x + 0.5) lies in [xLeft, xRight).
        int firstX = MAX(clipMinX, (int)ceilf(xLeft - 0.5f));
        int lastX = MIN(clipMaxX, (int)ceilf(xRight - 0.5f) - 1);

        for (int x = firstX; x <= lastX; ++x)
        {
            Vec2 p = {x + 0.5f, rowY};

            // Pixel is inside by construction - only compute the weights (no inside test).
            float alpha = V2Cross(V2Sub(v2.screenPosition, p), V2Sub(v3.screenPosition, p)) * invArea;
            float beta = V2Cross(V2Sub(v3.screenPosition, p), V2Sub(v1.screenPosition, p)) * invArea;
            float gamma = 1.f - alpha - beta;

            float denominator = alpha * v1.invW + beta * v2.invW + gamma * v3.invW;

            if (fabsf(denominator) < EPSILON)
                continue;

            int index = y * width + x;
            float depth = alpha * v1.depth + beta * v2.depth + gamma * v3.depth;
            if (depth < -1.f || depth > 1.f)
                continue; // outside the unit cube in z (in front of near / past far), same as the line clipping
            if (depth < renderer->depthBuffer[index])
            {
                Vec3 finalColor;

                // Rings: this pixel's height t (perspective-correct) -> is it in a shiny ring?
                bool shinyRing = false;
                if (ringsMode)
                {
                    float t = (blend[0] * alpha * v1.invW + blend[1] * beta * v2.invW + blend[2] * gamma * v3.invW) / denominator;
                    shinyRing = InShinyRing(t);
                }

                if (shadingMode == SHADING_FLAT)
                {
                    finalColor = shinyRing ? flatColorShiny : flatColor;
                }
                else if (shadingMode == SHADING_GOURAUD)
                {
                    Vec3 *colors = shinyRing ? gouraudColorsShiny : gouraudColors;
                    finalColor = V3MulS(
                        V3Add(
                            V3Add(
                                V3MulS(colors[0], alpha * v1.invW),
                                V3MulS(colors[1], beta * v2.invW)),
                            V3MulS(colors[2], gamma * v3.invW)),
                        1.0f / denominator);
                }
                else if (shadingMode == SHADING_PHONG){
                    Vec3 normal = V3Add(V3Add(V3MulS(normalsWorld[0], alpha * v1.invW), V3MulS(normalsWorld[1], beta * v2.invW)), V3MulS(normalsWorld[2], gamma * v3.invW));
                    normal = V3MulS(normal, 1.0f / denominator);
                    float normalLengthSquared = V3Dot(normal, normal);
                    if (normalLengthSquared < EPSILON * EPSILON)
                    {
                        continue; // Skip this pixel if the normal is too small
                    }
                    else
                    {
                        normal = V3Normalize(normal);
                    }
                    Vec3 position = V3Add(V3Add(V3MulS(positionsWorld[0], alpha * v1.invW), V3MulS(positionsWorld[1], beta * v2.invW)), V3MulS(positionsWorld[2], gamma * v3.invW));
                    position = V3MulS(position, 1.0f / denominator);

                    // Phong: blend value interpolated per pixel (perspective-correct, like the normal)
                    Material pixelMaterial = material;
                    if (ringsMode)
                    {
                        pixelMaterial = shinyRing ? *material2 : material;
                    }
                    else if (material2)
                    {
                        float t = (blend[0] * alpha * v1.invW + blend[1] * beta * v2.invW + blend[2] * gamma * v3.invW) / denominator;
                        pixelMaterial = MixMaterial(material, *material2, t);
                    }
                    finalColor = CalculateLighting(scene, pixelMaterial, position, normal);
                }
                if (renderer->settings->fogEnabled)
                {
                    // World position of this pixel (perspective-correct), then its distance from the camera
                    Vec3 fogPosition = V3Add(V3Add(V3MulS(positionsWorld[0], alpha * v1.invW), V3MulS(positionsWorld[1], beta * v2.invW)), V3MulS(positionsWorld[2], gamma * v3.invW));
                    fogPosition = V3MulS(fogPosition, 1.0f / denominator);
                    Vec3 toCamera = V3Sub(fogPosition, cameraPosition);
                    float distance = sqrtf(V3Dot(toCamera, toCamera));
                    finalColor = ApplyFog(renderer->settings, finalColor, distance);
                }
                Vec4 pixelColor = {finalColor.r, finalColor.g, finalColor.b, color.a};
                renderer->depthBuffer[index] = depth;
                PutPixel(renderer, x, y, pixelColor);
            }
        }
    }
}

static void LineDraw(Renderer *renderer, int x0, int y0, int x1, int y1, Vec4 color)
{
    int dx = x1 > x0 ? x1 - x0 : x0 - x1;
    int dy = y1 > y0 ? y0 - y1 : y1 - y0;
    int sx = x0 < x1 ? 1 : -1;
    int sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;

    for (;;)
    {
        PutPixel(renderer, x0, y0, color);
        if (x0 == x1 && y0 == y1)
            break;
        int e2 = 2 * err;
        if (e2 >= dy)
        {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx)
        {
            err += dx;
            y0 += sy;
        }
    }
}

// A square of 3x3 *screen* pixels centered on (x, y). With SSAA N that's (3N)x(3N) samples,
// so after downsampling it is still 3x3 on screen.
static void Draw3x3Square(Renderer *renderer, int x, int y, Vec4 colour)
{
    int size = 3 * SsaaFactor(renderer->settings);
    int start = -size / 2;
    for (int dx = start; dx < start + size; dx++)
    {
        for (int dy = start; dy < start + size; dy++)
        {
            PutPixel(renderer, x + dx, y + dy, colour);
        }
    }
}

static void CameraDraw(Renderer *renderer, int x, int y, Vec4 colour)
{
    // Draws a plus sign around x,y: 5 squares, one screen-square (3 screen pixels = 3N samples) apart
    int step = 3 * SsaaFactor(renderer->settings);
    Draw3x3Square(renderer, x, y, colour);
    Draw3x3Square(renderer, x + step, y, colour);
    Draw3x3Square(renderer, x - step, y, colour);
    Draw3x3Square(renderer, x, y + step, colour);
    Draw3x3Square(renderer, x, y - step, colour);
}

// 3D Liang-Barsky: clip the segment a->b to the unit cube -1 <= x,y,z <= 1.
// Done in clip space, BEFORE dividing by w (tutorial 4, slide 21): the cube is then -w <= x,y,z <= w,
// which also handles points behind the camera correctly (w < 0 there - dividing first would flip them).
// Each wall is written as a "distance" d that is >= 0 inside: w+x, w-x, w+y, w-y, w+z, w-z.
// Along the line d(alpha) = d1 + alpha*(d2 - d1), so it hits the wall at alpha = d1 / (d1 - d2).
// Returns false if no part of the segment is inside.
static bool ClipLine(Vec4 a, Vec4 b, Vec4 *outA, Vec4 *outB)
{
    float da[6] = {a.w + a.x, a.w - a.x, a.w + a.y, a.w - a.y, a.w + a.z, a.w - a.z};
    float db[6] = {b.w + b.x, b.w - b.x, b.w + b.y, b.w - b.y, b.w + b.z, b.w - b.z};
    float u1 = 0.f; // latest entry  (start of the visible range)
    float u2 = 1.f; // earliest exit (end of the visible range)

    for (int k = 0; k < 6; ++k)
    {
        if (da[k] < 0.f && db[k] < 0.f)
            return false; // both ends outside this wall -> the whole segment is outside
        if (da[k] < 0.f)
            u1 = MAX(u1, da[k] / (da[k] - db[k])); // start outside, end inside: entering
        else if (db[k] < 0.f)
            u2 = MIN(u2, da[k] / (da[k] - db[k])); // start inside, end outside: exiting
        // both inside (includes "parallel and inside"): this wall doesn't restrict the line
    }

    if (u1 > u2)
        return false; // exits before it enters - misses the cube

    *outA = V4Lerp(a, u1, b);
    *outB = V4Lerp(a, u2, b);
    return true;
}

// Clip a segment given in clip space, then divide by w, map to the screen and draw it
static void DrawLineClipped(Renderer *renderer, Vec4 aClip, Vec4 bClip, Mat4 fromCameraToScreen, Camera *camera, RenderSettings *settings, Vec4 color)
{
    Vec4 a, b;
    if (!ClipLine(aClip, bClip, &a, &b))
        return;
    if (a.w < EPSILON || b.w < EPSILON) // can't happen after clipping (inside the cube w > 0), just a safety net
        return;
    Vec2 sa = mapToScreenRange((Vec3){a.x / a.w, a.y / a.w, a.z / a.w}, fromCameraToScreen, camera, settings);
    Vec2 sb = mapToScreenRange((Vec3){b.x / b.w, b.y / b.w, b.z / b.w}, fromCameraToScreen, camera, settings);
    LineDraw(renderer, (int)sa.x, (int)sa.y, (int)sb.x, (int)sb.y, color);
}

static void DrawSegmentWorld(Renderer *renderer, Vec3 a_world, Vec3 b_world, Mat4 fromWorldToCamera,
                             Mat4 fromCameraToScreen, Camera *camera, RenderSettings *settings, Vec4 color)
{
    Mat4 fromWorldToClip = M4MulM4(fromCameraToScreen, fromWorldToCamera);
    Vec4 a = M4MulV4(fromWorldToClip, (Vec4){a_world.x, a_world.y, a_world.z, 1.f});
    Vec4 b = M4MulV4(fromWorldToClip, (Vec4){b_world.x, b_world.y, b_world.z, 1.f});
    DrawLineClipped(renderer, a, b, fromCameraToScreen, camera, settings, color);
}

static Mat3 NormalMatrix(Mat4 m)
{
    Mat3 m3 = {.r0 = m.r0.xyz, .r1 = m.r1.xyz, .r2 = m.r2.xyz};
    return M3Transpose(M3Inverse(m3));
}

//--------------------------------------Actually Rendering the Scene------------------------------------

// (Re)allocate the sample color + depth buffers when the window size or the SSAA factor changed
static void EnsureSampleBuffers(Renderer *renderer)
{
    int n = SsaaFactor(renderer->settings);
    int w = renderer->settings->width * n;
    int h = renderer->settings->height * n;
    if (renderer->samplePixels == NULL || w != renderer->sampleWidth || h != renderer->sampleHeight)
    {
        renderer->samplePixels = MemRealloc(renderer->samplePixels, w * h * sizeof(*renderer->samplePixels));
        renderer->depthBuffer = MemRealloc(renderer->depthBuffer, w * h * sizeof(*renderer->depthBuffer));
        renderer->sampleWidth = w;
        renderer->sampleHeight = h;
    }
}

// SSAA downsampling: every screen pixel = the average of its NxN block of samples
static void Downsample(Renderer *renderer)
{
    RenderSettings *settings = renderer->settings;
    int n = SsaaFactor(settings);
    float invCount = 1.f / (float)(n * n);
    for (int y = 0; y < settings->height; ++y)
    {
        for (int x = 0; x < settings->width; ++x)
        {
            Vec4 sum = {0};
            for (int sy = 0; sy < n; ++sy)
            {
                Vec4 *row = &renderer->samplePixels[(y * n + sy) * renderer->sampleWidth + x * n];
                for (int sx = 0; sx < n; ++sx)
                {
                    sum.r += row[sx].r;
                    sum.g += row[sx].g;
                    sum.b += row[sx].b;
                }
            }
            renderer->pixels[y * settings->width + x] = (Vec4){sum.r * invCount, sum.g * invCount, sum.b * invCount, 1.f};
        }
    }
}

static void RenderSceneSamples(Scene *scene, Renderer *renderer, double time);

void RenderScene(Scene *scene, Renderer *renderer, double time)
{
    EnsureSampleBuffers(renderer);
    RenderSceneSamples(scene, renderer, time); // draws everything into the sample buffer
    Downsample(renderer);                      // sample buffer -> screen pixels
}

static void RenderSceneSamples(Scene *scene, Renderer *renderer, double time)
{
    // Note that 'TextFormat' uses global storage for the strings it returns, so don't save pointers
    // to those directly if you need to store them long-term, copy the result into a persistant buffer.
    DrawText(TextFormat("Drawing scene with %d models", arrlen(scene->models)), 400, 100, 10, BLACK);
    RenderSettings *settings = renderer->settings;

    // Drawing the background (fog color if fog is on and "fog as background" is checked, else the tint)
    Vec3 background = (settings->fogEnabled && settings->fogAsBackground) ? settings->fogColor : settings->tint.rgb;
    for (int y = 0; y < renderer->sampleHeight; ++y)
    {
        for (int x = 0; x < renderer->sampleWidth; ++x)
        {
            renderer->depthBuffer[y * renderer->sampleWidth + x] = FLT_MAX;
            Vec4 *pixel = &renderer->samplePixels[y * renderer->sampleWidth + x];
            pixel->r = background.r;
            pixel->g = background.g;
            pixel->b = background.b;
            pixel->a = 1.f;
        }
    }

    if (scene->activeCameraIndex < 0 || scene->activeCameraIndex >= arrlen(scene->cameras))
        return;
    Camera *camera = &scene->cameras[scene->activeCameraIndex];
    camera->viewMatrix = M4LookAt(camera->Position, camera->Target, camera->up);
    Mat4 fromCameraToScreen = {};
    Mat4 fromWorldToCamera = camera->viewMatrix;
    Vec4 white = {1.f, 1.f, 1.f, 1.f};
    Vec4 modelColors[] = {
        {1.f, 0.f, 0.f, 1.f}, // Red
        {0.f, 1.f, 0.f, 1.f}, // Green
        {0.f, 0.f, 1.f, 1.f}, // Blue
        {1.f, 1.f, 0.f, 1.f}, // Yellow
        {1.f, 0.f, 1.f, 1.f}, // Magenta
        {0.f, 1.f, 1.f, 1.f}  // Cyan
    };

    int colorCount = sizeof(modelColors) / sizeof(modelColors[0]);
    if (camera->projectionType == ORTHOGRAPHIC)
    {
        fromCameraToScreen = getM4Orthographic(camera);
    }
    else if (camera->projectionType == PERSPECTIVE)
    {
        fromCameraToScreen = getM4Perspective(camera);
    }
    // Widen the view to the window's shape (see ViewStretch). Every use of fromCameraToScreen below
    // (triangles, lines, clipping, light/camera markers) gets the same stretched unit cube.
    fromCameraToScreen = M4MulM4(ViewStretchMatrix(settings), fromCameraToScreen);

    // Going through every triangle on the model, projecting the 3D corners into 2D using the camera,
    // then drawing lines between them. We will also save the points with the max/min coordinate in each axis
    // in order to later draw the bounding boxes
    for (int modelIndex = 0; modelIndex < arrlen(scene->models); ++modelIndex)
    {
        Model model = scene->models[modelIndex];
        if (model.hidden)
            continue;
        ObjTriangle *triangles = model.triangles;
        Vec4 modelColor = modelColors[modelIndex % colorCount];
        Mat4 T = M4Diag(1, 1, 1, 1);
        T.s03 = model.position.x;
        T.s13 = model.position.y;
        T.s23 = model.position.z;
        // Scale first (model space), then rotate, then translate
        Mat4 fromModelToWorld = M4MulM4(T, M4MulM4(model.Rz, M4MulM4(model.Ry, M4MulM4(model.Rx, M4ScaleV3(model.scale)))));
        Mat3 normalMatrix = NormalMatrix(fromModelToWorld);

        const float normalLength = 0.2f; // world units
        Vec4 red = {1.f, 0.f, 0.f, 1.f};
        Vec4 green = {0.f, 1.f, 0.f, 1.f};

        float x_max = 0;
        float x_min = 0;
        float y_max = 0;
        float y_min = 0;
        float z_max = 0;
        float z_min = 0;

        // Non-uniform material (height): the model-space height range, so each vertex gets
        // t = (y - heightMin) / (heightMax - heightMin): 0 at the bottom, 1 at the top
        const Material *material2 = NULL; // NULL = uniform material
        Material heightTop = HeightTopMaterial();
        float heightMin = 0.f, heightRange = 1.f;
        if ((model.materialMode == MATERIAL_HEIGHT || model.materialMode == MATERIAL_RINGS) && arrlen(model.vertices) > 0)
        {
            material2 = &heightTop;
            float heightMax = model.vertices[0].y;
            heightMin = model.vertices[0].y;
            for (int v = 1; v < arrlen(model.vertices); ++v)
            {
                heightMin = MIN(heightMin, model.vertices[v].y);
                heightMax = MAX(heightMax, model.vertices[v].y);
            }
            heightRange = MAX(heightMax - heightMin, EPSILON); // flat model: avoid dividing by 0
        }

        for (int i = 0; i < arrlen(triangles); i += 1)
        {
            Vec3 normalsWorld[3] = {0};

            Vec3 v1_model = model.vertices[triangles[i].corners[0].values[0] - 1];
            Vec3 v2_model = model.vertices[triangles[i].corners[1].values[0] - 1];
            Vec3 v3_model = model.vertices[triangles[i].corners[2].values[0] - 1];

            if (i == 0)
            {
                x_max = x_min = v1_model.x;
                y_max = y_min = v1_model.y;
                z_max = z_min = v1_model.z;
            }
            else
            {
                x_max = MAX(x_max, MAX(v1_model.x, MAX(v2_model.x, v3_model.x)));
                y_max = MAX(y_max, MAX(v1_model.y, MAX(v2_model.y, v3_model.y)));
                z_max = MAX(z_max, MAX(v1_model.z, MAX(v2_model.z, v3_model.z)));
                x_min = MIN(x_min, MIN(v1_model.x, MIN(v2_model.x, v3_model.x)));
                y_min = MIN(y_min, MIN(v1_model.y, MIN(v2_model.y, v3_model.y)));
                z_min = MIN(z_min, MIN(v1_model.z, MIN(v2_model.z, v3_model.z)));
            }

            if (TriangleBehindCamera(v1_model, v2_model, v3_model, fromModelToWorld, fromWorldToCamera, camera->zBounds.y))
                continue;

            for (int c = 0; c < 3; ++c)
            {
                int nIdx = triangles[i].corners[c].values[2]; // 1-based, 0 = no normal
                if (nIdx <= 0 || nIdx > arrlen(model.normals))
                    continue;
                normalsWorld[c] = V3Normalize(M3MulV3(normalMatrix, model.normals[nIdx - 1]));
            }

            RasterVertex rv1, rv2, rv3;

            if (!ModelToRasterVertex(v1_model, fromModelToWorld, fromWorldToCamera, fromCameraToScreen, camera, settings, &rv1) ||
                !ModelToRasterVertex(v2_model, fromModelToWorld, fromWorldToCamera, fromCameraToScreen, camera, settings, &rv2) ||
                !ModelToRasterVertex(v3_model, fromModelToWorld, fromWorldToCamera, fromCameraToScreen, camera, settings, &rv3))
            {
                continue;
            }

            Vec2 v1 = rv1.screenPosition;
            Vec2 v2 = rv2.screenPosition;
            Vec2 v3 = rv3.screenPosition;
            Vec4 black = {0.f, 0.f, 0.f, 1.f};

            Vec3 positionsWorld[3] = {M4MulV3(fromModelToWorld, v1_model),M4MulV3(fromModelToWorld, v2_model),M4MulV3(fromModelToWorld, v3_model)};

            float blend[3] = {0.f, 0.f, 0.f};
            if (material2)
            {
                blend[0] = (v1_model.y - heightMin) / heightRange;
                blend[1] = (v2_model.y - heightMin) / heightRange;
                blend[2] = (v3_model.y - heightMin) / heightRange;
            }

            RasterizeTriangle(renderer, scene, model.material, material2, model.materialMode == MATERIAL_RINGS, blend, model.shadingMode, rv1, rv2, rv3, normalsWorld, positionsWorld, modelColor);

            // LineDrawDepth(renderer, v1, rv1.depth, v2, rv2.depth, black);
            // LineDrawDepth(renderer, v1, rv1.depth, v3, rv3.depth, black);
            // LineDrawDepth(renderer, v3, rv3.depth, v2, rv2.depth, black);

            if (model.showFaceNormals)
            {
                // One normal per triangle, computed from its edges, drawn from the triangle's center (red)
                Vec3 center_model = V3MulS(V3Add(V3Add(v1_model, v2_model), v3_model), 1.f / 3.f);
                Vec3 n_model = V3Cross(V3Sub(v2_model, v1_model), V3Sub(v3_model, v1_model));
                Vec3 n_world = V3Normalize(M3MulV3(normalMatrix, n_model));
                Vec3 start = M4MulV3(fromModelToWorld, center_model);
                Vec3 end = V3Add(start, V3MulS(n_world, normalLength));
                DrawSegmentWorld(renderer, start, end, fromWorldToCamera, fromCameraToScreen, camera, settings, red);
            }
            if (model.showVertexNormals)
            {
                // One normal per triangle corner, read from the model's normal data, drawn from the vertex (green)
                Vec3 corners_model[3] = {v1_model, v2_model, v3_model};
                for (int c = 0; c < 3; ++c)
                {
                    int nIdx = triangles[i].corners[c].values[2]; // 1-based, 0 = no normal
                    if (nIdx <= 0 || nIdx > arrlen(model.normals))
                        continue;
                    Vec3 n_world = V3Normalize(M3MulV3(normalMatrix, model.normals[nIdx - 1]));
                    Vec3 start = M4MulV3(fromModelToWorld, corners_model[c]);
                    Vec3 end = V3Add(start, V3MulS(n_world, normalLength));
                    DrawSegmentWorld(renderer, start, end, fromWorldToCamera, fromCameraToScreen, camera, settings, green);
                }
            }
        }

        if (model.showBoundingBox)
        {
            // Here we draw the bounding box: 12 lines connecting the 8 corners to form the box
            // Corners go to clip space (not divided by w yet); each edge is then clipped to the unit cube
            Vec4 c[8] = {};
            for (int i = 0; i < 8; ++i)
            {
                Vec3 c_model = (Vec3){(i & 1) ? x_max : x_min,
                                      (i & 2) ? y_max : y_min,
                                      (i & 4) ? z_max : z_min};
                c[i] = modelToClip(c_model, fromModelToWorld, fromWorldToCamera, fromCameraToScreen);
            }
            for (int i = 0; i < 8; ++i)
                for (int b = 1; b <= 4; b <<= 1)
                    if (!(i & b))
                        DrawLineClipped(renderer, c[i], c[i | b], fromCameraToScreen, camera, settings, white);
        }
    }
    // Draw active light source
    int lightCount = arrlen(scene->lights);

    for (int i = 0; i < lightCount; ++i)
    {
        LightSource *light = &scene->lights[i];

        if (light->hidden)
            continue;

        if (CameraBehind(light->position,
                         fromWorldToCamera,
                         camera->zBounds.y))
            continue;

        Vec3 lightScreen = worldToScreen(
            light->position,
            fromWorldToCamera,
            fromCameraToScreen);

        // Ignore lights outside the camera's view.
        if (lightScreen.x < -1.f || lightScreen.x > 1.f ||
            lightScreen.y < -1.f || lightScreen.y > 1.f)
            continue;

        Vec2 lightPosition = mapToScreenRange(
            lightScreen,
            fromCameraToScreen,
            camera,
            settings);

        Vec4 lightColor;

        if (i == scene->activeLightIndex)
        {
            // Active light: yellow
            lightColor = (Vec4){1.f, 1.f, 0.f, 1.f};
        }
        else
        {
            // Inactive lights: cyan
            lightColor = (Vec4){0.f, 1.f, 1.f, 1.f};
        }

        CameraDraw(
            renderer,
            (int)lightPosition.x,
            (int)lightPosition.y,
            lightColor);
    }
    if (settings->showCameraWidgets)
    {
        for (int i = 0; i < arrlen(scene->cameras); i++)
        {
            if (i == scene->activeCameraIndex || scene->cameras[i].hidden)
                continue; // skip self and hidden cameras
            Camera *camera_to_show = &scene->cameras[i];
            if (!CameraBehind(camera_to_show->Position, fromWorldToCamera, camera->zBounds.y))
            {
                Vec3 camera_position_screen = worldToScreen(camera_to_show->Position, fromWorldToCamera, fromCameraToScreen);
                Vec2 camera_position = mapToScreenRange(camera_position_screen, fromCameraToScreen, camera, settings);
                CameraDraw(renderer, camera_position.x, camera_position.y, white);
            }
        }
    }
}

#endif // RENDERER_IMPLEMENTED
#endif // RENDERER_IMPLEMENTATION