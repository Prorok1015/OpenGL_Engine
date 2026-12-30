#2281: res::vfs_resolver gains a constructor with res::file_work at the end (the old one stays) and the member m_file_work
in its padding: the size and the offsets of the other members stay. The type is not in the layout key, though
resource_system::registrate_resolver<res::vfs_resolver> allocates it in the module; a test pins its size.
ds::task_system gains run_queued. res::mount_pack (base-only, not in the SDK) takes a res::file_work.
No type of the layout key changes: the layout key stays.
