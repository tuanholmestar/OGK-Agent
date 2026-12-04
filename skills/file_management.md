---
name: file_management
description: Safely inspect, create, and update project files while preserving existing work.
keywords:
  - file management
  - project files
  - read file
  - write file
---
# File management

Use this workflow for requests to inspect or change files:

1. Identify the exact files and behavior in scope. Read the relevant source, tests, and conventions before editing.
2. Prefer the repository's existing file tools and editing patterns. Do not assume a path, file format, or overwrite policy that has not been established.
3. Before editing, account for existing user changes. Make a narrow patch and preserve unrelated work.
4. For new files, use the expected directory and naming convention. For edits, retain surrounding style and update directly related tests or documentation.
5. After editing, inspect the focused diff, run the smallest relevant validation, and report any validation that could not be completed.

Do not delete or replace files merely to make a change easier. Never include credentials or other secrets in source files, test fixtures, logs, or generated output. If a file operation is destructive or the intended target is ambiguous, stop and clarify rather than guessing.
