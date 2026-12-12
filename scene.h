#if !defined(SCENE_HEADER)
#define SCENE_HEADER

#include "model.h"
#include "math.h"

typedef enum {
    ORTHOGRAPHIC = 0,
    PERSPECTIVE = 1,
} ProjectionType;
typedef enum
{
    LIGHT_AMBIENT = 0,
    LIGHT_POINT,
    LIGHT_PARALLEL
} LightType;

typedef struct LightSource
{
    LightType type;

    Vec3 color;
    float intensity;

    // Relevant for Point Light
    Vec3 position;

    // Relevant for Parallel Light
    Vec3 direction;

    bool enabled;
    bool hidden;
} LightSource;

typedef struct Camera {
    Vec3 Position;
    Vec3 Target;
    Vec2 xBounds; //left, right
    Vec2 yBounds; //bottom, top
    Vec2 zBounds; //zFar, zNear
    Vec3 up;
    //Vec3 euclideanBasis[3];
    //Vec4 homogeneousBasis[4];
    Mat4 viewMatrix;
    float fov;
    ProjectionType projectionType;
    bool hidden;
    // TODO(student)
} Camera;

typedef struct Scene {
    Model *models;
    Camera *cameras;
    LightSource *lights;
	
	int activeModelIndex;
	int activeCameraIndex;
    int activeLightIndex;
    bool advanceTime;
    float step;
} Scene;

void AddModel(Scene *scene, Model model);

void RemoveModel(Scene *scene, int modelIndex);
void AddCamera(Scene *scene, Camera camera);
void RemoveCamera(Scene *scene, int cameraIndex);
void AddLight(Scene *scene, LightSource light);
void RemoveLight(Scene *scene, int lightIndex);
Camera DefaultCamera(void);
LightSource DefaultLight(void);

#endif // SCENE_HEADER

// Scene Implementation
#if defined(SCENE_IMPLEMENTATION) 
#if !defined(SCENE_IMPLEMENTED)
#define SCENE_IMPLEMENTED

#include "stb_ds.h" // For dynamic arrays

void AddModel(Scene *scene, Model model) {
    model.Rx = model.Ry = model.Rz = M4Identity();
    model.scale = (Vec3){1,1,1};
    arrput(scene->models, model);
}

void RemoveModel(Scene *scene, int modelIndex) {
    FreeModel(&scene->models[modelIndex]);
    arrdel(scene->models, modelIndex);
}

void AddCamera(Scene *scene, Camera camera) {
    arrput(scene->cameras, camera);
}

void RemoveCamera(Scene *scene, int cameraIndex) {
    arrdel(scene->cameras, cameraIndex);
}

// scene.h (implementation section)
Camera DefaultCamera(void) {
    return (Camera){
        .Position = {0, 0, 5}, .Target = {0, 0, 0}, .up = {0, 1, 0},
        .xBounds = {-2, 2}, .yBounds = {-2, 2},
        .zBounds = {100.f, 0.1f},  // (far, near)   
        .projectionType = PERSPECTIVE,
        .fov = 1.0472f,             // 60° in radians
    };
}

void AddLight(Scene *scene, LightSource light)
{
    arrput(scene->lights, light);
}

void RemoveLight(Scene *scene, int lightIndex)
{
    arrdel(scene->lights, lightIndex);
}

// scene.h (implementation section)
LightSource DefaultLight(void)
{
    return (LightSource){
        .type = LIGHT_POINT,
        .color = {1.f, 1.f, 1.f},
        .intensity = 1.f,
        .position = {0.f, 2.f, 2.f},
        .direction = {0.f, 0.f, -1.f},
        .enabled = true,
        .hidden = false,};
}

#endif // SCENE_IMPLEMENTED
#endif // SCENE_IMPLEMENTATION