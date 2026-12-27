#pragma once
#include <snk/common/common.h>
#include <glm/gtx/euler_angles.hpp>

namespace eng {
	class transform3d final
	{
	public:
		transform3d() = default;
		// Not glm::decompose: it gives up on a determinant below epsilon, which a uniform scale under 0.005 already has,
		// and leaves an identity behind (#2129).
		explicit transform3d(glm::mat4 matrix)
			: pos(matrix[3])
		{
			glm::mat3 axes(matrix);
			scale.x = glm::length(axes[0]);
			if (scale.x > 0.f) axes[0] /= scale.x;
			axes[1] -= axes[0] * glm::dot(axes[0], axes[1]);
			scale.y = glm::length(axes[1]);
			if (scale.y > 0.f) axes[1] /= scale.y;
			axes[2] -= axes[0] * glm::dot(axes[0], axes[2]) + axes[1] * glm::dot(axes[1], axes[2]);
			scale.z = glm::length(axes[2]);
			if (scale.z > 0.f) axes[2] /= scale.z;
			// A flat matrix has no orientation to read.
			if (scale.x == 0.f || scale.y == 0.f || scale.z == 0.f) return;
			if (glm::dot(axes[0], glm::cross(axes[1], axes[2])) < 0.f) {
				scale = -scale;
				axes = -axes;
			}
			rotation = glm::quat_cast(axes);
		}
		~transform3d() = default;
		transform3d(const transform3d&) = default;
		transform3d(transform3d&&) = default;
		transform3d& operator= (const transform3d&) = default;
		transform3d& operator= (transform3d&&) = default;

		glm::vec3 forward() const { return glm::rotate(get_rotation(), glm::vec3(0.0f, 0.0f, 1.0f)); }
		glm::vec3 back() const { return -forward(); }
		glm::vec3 right() const { return glm::rotate(get_rotation(), glm::vec3(1.0f, 0.0f, 0.0f)); }
		glm::vec3 left() const { return -right(); }
		glm::vec3 up() const { return glm::rotate(get_rotation(), glm::vec3(0.0f, 1.0f, 0.0f)); }
		glm::vec3 down() const { return -up(); }

		glm::mat4 to_matrix() const {
			return glm::translate(glm::mat4(1.0f), pos) * glm::toMat4(rotation) * glm::scale(glm::mat4(1.0f), scale);
		}

		// In the order of set_euler_angles and of a node's matrix (yawPitchRoll(y, x, z)): glm::eulerAngles is another one.
		glm::vec3 get_euler_angles() const {
			float yaw = 0.f, pitch = 0.f, roll = 0.f;
			glm::extractEulerAngleYXZ(glm::toMat4(rotation), yaw, pitch, roll);
			return glm::vec3(pitch, yaw, roll);
		}

		glm::vec3 get_angles_degrees() const {
			return glm::degrees(get_euler_angles());
		}

		float get_pitch() const { return get_euler_angles().x; }
		void add_pitch(float radian) { rotation = glm::normalize(rotation * glm::angleAxis(radian, glm::vec3(1.0f, 0.0f, 0.0f)));  }

		float get_roll() const { return get_euler_angles().z; }
		void add_roll(float radian) { rotation = glm::normalize(rotation * glm::angleAxis(radian, glm::vec3(0.0f, 0.0f, 1.0f))); }

		float get_yaw() const { return get_euler_angles().y; }
		void add_yaw(float radian) { rotation = glm::normalize(rotation * glm::angleAxis(radian, glm::vec3(0.0f, 1.0f, 0.0f))); }


		void set_euler_angles(const glm::vec3& radians)
		{
			rotation = eulerToQuat(radians);
		}

		glm::vec3 get_pos() const { return pos; }
		void set_pos(glm::vec3 val) { pos = val; }

		glm::vec3 get_scale() const { return scale; }
		void set_scale(glm::vec3 val) { scale = val; }

		glm::quat get_rotation() const { return rotation; }
		void set_rotation(glm::quat new_orientation) { rotation = new_orientation; }

		glm::quat eulerToQuat(const glm::vec3& eulerAngles) {
			glm::quat yawQuat = glm::angleAxis(eulerAngles.y, glm::vec3(0.0f, 1.0f, 0.0f));
			glm::quat pitchQuat = glm::angleAxis(eulerAngles.x, glm::vec3(1.0f, 0.0f, 0.0f));
			glm::quat rollQuat = glm::angleAxis(eulerAngles.z, glm::vec3(0.0f, 0.0f, 1.0f));
			return yawQuat * pitchQuat * rollQuat; // YXZ order
		}

	private:
		glm::quat rotation{ glm::vec3{0.f} };
		glm::vec3 scale{ 1 };
		glm::vec3 pos{ 0 };
	};

}
