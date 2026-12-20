// Port of the pyperformance raytracer by Callum and Tony Garnock-Jones.
// See workloads/PYPerformance-LICENSE and the attribution in
// workloads/raytrace.py.
#include "cpp_benchmarks.h"

#include <algorithm>
#include <array>
#include <benchmark/benchmark.h>
#include <cmath>
#include <optional>
#include <stdexcept>
#include <vector>

namespace benchmark_cpp
{
    namespace
    {
        constexpr double epsilon = 0.00001;
        constexpr double pi = 3.141592653589793;

        struct Vector
        {
            double x, y, z;

            Vector operator+(Vector other) const
            {
                return {x + other.x, y + other.y, z + other.z};
            }

            Vector operator-(Vector other) const
            {
                return {x - other.x, y - other.y, z - other.z};
            }

            Vector scale(double factor) const
            {
                return {factor * x, factor * y, factor * z};
            }

            double dot(Vector other) const
            {
                return (x * other.x + y * other.y) + z * other.z;
            }

            Vector cross(Vector other) const
            {
                return {y * other.z - z * other.y, z * other.x - x * other.z,
                        x * other.y - y * other.x};
            }

            Vector normalized() const
            {
                return scale(1.0 / std::sqrt(dot(*this)));
            }

            Vector reflect_through(Vector normal) const
            {
                return *this - normal.scale(dot(normal)).scale(2);
            }
        };

        struct Ray
        {
            Vector point;
            Vector direction;

            Ray(Vector origin, Vector direction_)
                : point(origin), direction(direction_.normalized())
            {
            }
        };

        struct Shape
        {
            virtual std::optional<double> intersection(Ray ray) const = 0;
            virtual Vector normal_at(Vector point) const = 0;
            virtual ~Shape() = default;
        };

        struct Sphere final : Shape
        {
            Vector center;
            double radius;

            Sphere(Vector center_, double radius_)
                : center(center_), radius(radius_)
            {
            }

            std::optional<double> intersection(Ray ray) const override
            {
                const Vector center_offset = center - ray.point;
                const double v = center_offset.dot(ray.direction);
                const double discriminant =
                    radius * radius -
                    (center_offset.dot(center_offset) - v * v);
                if(discriminant < 0)
                    return std::nullopt;
                return v - std::sqrt(discriminant);
            }

            Vector normal_at(Vector point) const override
            {
                return (point - center).normalized();
            }
        };

        struct Halfspace final : Shape
        {
            Vector normal;

            explicit Halfspace(Vector normal_) : normal(normal_.normalized()) {}

            std::optional<double> intersection(Ray ray) const override
            {
                const double v = ray.direction.dot(normal);
                if(v == 0)
                    return std::nullopt;
                return 1 / -v;
            }

            Vector normal_at(Vector) const override { return normal; }
        };

        struct Surface
        {
            Vector base;
            explicit Surface(Vector base_) : base(base_) {}
            virtual Vector color_at(Vector) const { return base; }
            virtual ~Surface() = default;
        };

        struct Checkerboard final : Surface
        {
            Checkerboard() : Surface({1, 1, 1}) {}

            Vector color_at(Vector point) const override
            {
                const int sum = static_cast<int>(std::abs(point.x) + 0.5) +
                                static_cast<int>(std::abs(point.y) + 0.5) +
                                static_cast<int>(std::abs(point.z) + 0.5);
                return sum % 2 ? Vector{0, 0, 0} : base;
            }
        };

        struct Object
        {
            const Shape &shape;
            const Surface &surface;
        };

        struct Scene
        {
            std::array<Object, 8> objects;
            std::array<Vector, 2> lights = {{{30, 30, 10}, {-10, 100, 30}}};

            bool light_is_visible(Vector light, Vector point) const
            {
                for(const auto &object: objects)
                {
                    auto distance =
                        object.shape.intersection(Ray(point, light - point));
                    if(distance && *distance > epsilon)
                        return false;
                }
                return true;
            }

            Vector ray_color(Ray ray, int depth = 0) const
            {
                if(depth > 3)
                    return {0, 0, 0};

                std::array<std::optional<double>, 8> intersections;
                for(size_t i = 0; i < objects.size(); ++i)
                    intersections[i] = objects[i].shape.intersection(ray);
                std::optional<double> closest;
                size_t object_index = 0;
                for(size_t i = 0; i < objects.size(); ++i)
                {
                    const auto distance = intersections[i];
                    if(distance && *distance > -epsilon &&
                       (!closest || *distance < *closest))
                    {
                        closest = distance;
                        object_index = i;
                    }
                }
                if(!closest)
                    return {0, 0, 0};

                const Object &hit = objects[object_index];
                const Vector point = ray.point + ray.direction.scale(*closest);
                const Vector normal = hit.shape.normal_at(point);
                const Vector base = hit.surface.color_at(point);
                const Ray reflected(point,
                                    ray.direction.reflect_through(normal));
                Vector color = ray_color(reflected, depth + 1).scale(0.2);
                double lambert = 0;
                for(const Vector light: lights)
                {
                    if(light_is_visible(light, point))
                    {
                        const double contribution =
                            (light - point).normalized().dot(normal);
                        if(contribution > 0)
                            lambert += contribution;
                    }
                }
                color = color + base.scale(0.6 * std::min(1.0, lambert));
                return color + base.scale(1.0 - 0.2 - 0.6);
            }
        };

        uint8_t channel(double value)
        {
            return static_cast<uint8_t>(
                std::clamp(static_cast<int>(value * 255), 0, 255));
        }

        std::vector<uint8_t> render(size_t size)
        {
            std::vector<uint8_t> pixels(size * size * 3);
            for(size_t i = 2; i < pixels.size(); i += 3)
                pixels[i] = 255;

            const Sphere spheres[] = {
                {{1, 3, -10}, 2},
                {{-3 - 0 * 0.4, 2.3, -5}, 0.4},
                {{-3 - 1 * 0.4, 2.3, -5}, 0.4},
                {{-3 - 2 * 0.4, 2.3, -5}, 0.4},
                {{-3 - 3 * 0.4, 2.3, -5}, 0.4},
                {{-3 - 4 * 0.4, 2.3, -5}, 0.4},
                {{-3 - 5 * 0.4, 2.3, -5}, 0.4},
            };
            const Surface surfaces[] = {
                Surface({1, 1, 0}),
                Surface({0 / 6.0, 1 - 0 / 6.0, 0.5}),
                Surface({1 / 6.0, 1 - 1 / 6.0, 0.5}),
                Surface({2 / 6.0, 1 - 2 / 6.0, 0.5}),
                Surface({3 / 6.0, 1 - 3 / 6.0, 0.5}),
                Surface({4 / 6.0, 1 - 4 / 6.0, 0.5}),
                Surface({5 / 6.0, 1 - 5 / 6.0, 0.5}),
            };
            const Vector up{0, 1, 0};
            const Halfspace plane(up);
            const Checkerboard checkerboard;
            const Scene scene{{{{spheres[0], surfaces[0]},
                                {spheres[1], surfaces[1]},
                                {spheres[2], surfaces[2]},
                                {spheres[3], surfaces[3]},
                                {spheres[4], surfaces[4]},
                                {spheres[5], surfaces[5]},
                                {spheres[6], surfaces[6]},
                                {plane, checkerboard}}}};

            const double half_width = std::tan(pi * (45 / 2.0) / 180.0);
            const double half_height = 0.75 * half_width;
            const double width_step =
                half_width * 2 / static_cast<double>(size - 1);
            const double height_step =
                half_height * 2 / static_cast<double>(size - 1);
            const Vector eye_point{0, 1.8, 10};
            const Ray eye(eye_point, Vector{0, 3, 0} - eye_point);
            const Vector view_right = eye.direction.cross(up).normalized();
            const Vector view_up = view_right.cross(eye.direction).normalized();
            for(size_t y = 0; y < size; ++y)
            {
                for(size_t x = 0; x < size; ++x)
                {
                    const Vector horizontal = view_right.scale(
                        static_cast<double>(x) * width_step - half_width);
                    const Vector vertical = view_up.scale(
                        static_cast<double>(y) * height_step - half_height);
                    const Vector color = scene.ray_color(
                        Ray(eye.point, eye.direction + horizontal + vertical));
                    const size_t i = ((size - y - 1) * size + x) * 3;
                    pixels[i] = channel(color.x);
                    pixels[i + 1] = channel(color.y);
                    pixels[i + 2] = channel(color.z);
                }
            }
            return pixels;
        }
    }  // namespace

    void validate_raytrace()
    {
        uint32_t checksum = 0;
        for(uint8_t byte: render(100))
            checksum = checksum * 31 + byte;
        if(checksum != 0x882ce672)
            throw std::runtime_error("unexpected raytrace image");
    }

    int64_t raytrace_run(int64_t size)
    {
        auto pixels = render(static_cast<size_t>(size));
        benchmark::DoNotOptimize(pixels.data());
        benchmark::ClobberMemory();
        return 0;
    }
}  // namespace benchmark_cpp
