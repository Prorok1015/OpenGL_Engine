#2281: res::vfs_resolver gains a constructor with res::file_work at the end (the old one stays) and a member at its end;
modules get resolvers from the engine and do not make them. ds::task_system gains run_queued. res::mount_pack
(base-only, not in the SDK) takes a res::file_work. No type of the layout key changes: the layout key stays.
