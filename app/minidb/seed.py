"""
Deterministic College Demo Dataset Seeder for MiniDB
====================================================
Seeds three tables directly into fixed-size binary pages on disk:
  - students    (800 rows, ~55 pages at 1 KB)
  - courses     (100 rows, ~8 pages)
  - enrollments (2000 rows, ~130 pages)
"""

import os
import random
import shutil
from typing import Dict, Any

from .storage import Catalog, FileDisk, encode_page_id


FIRST_NAMES = [
    "Aarav", "Diya", "Rohan", "Ananya", "Vikram", "Priya", "Karthik", "Sneha",
    "Arjun", "Meera", "Siddharth", "Kavya", "Nikhil", "Riya", "Pranav", "Ishita",
    "Aditya", "Tanvi", "Varun", "Neha", "Rahul", "Pooja", "Harsh", "Shreya",
]
LAST_NAMES = [
    "Sharma", "Patel", "Reddy", "Nair", "Kulkarni", "Iyer", "Rao", "Verma",
    "Gupta", "Joshi", "Bhat", "Desai", "Menon", "Shetty", "Hegde", "Kumar",
]
BRANCHES = ["CSE", "ISE", "ECE", "EEE", "ME", "AI"]
SEMESTERS = ["2025-Odd", "2025-Even", "2026-Odd", "2026-Even"]
GRADES = ["S", "A", "B", "C", "D"]
COURSE_TOPICS = [
    "Database Systems", "Operating Systems", "Data Structures", "Algorithms",
    "Computer Networks", "Machine Learning", "Distributed Systems", "Compilers",
    "Software Engineering", "Cloud Computing", "Cyber Security", "Data Mining",
]


def _bulk_write_table(catalog: Catalog, disk: FileDisk, tname: str, rows: list) -> None:
    meta = catalog.get_table(tname)
    tid = meta["table_id"]
    pk = meta["primary_key"]

    page_rows = []
    for row in rows:
        if page_rows and not disk.can_fit(page_rows, row):
            pno = catalog.allocate_page(tname)
            disk.write_page(encode_page_id(tid, pno), page_rows)
            for r in page_rows:
                meta["pk_index"][str(r[pk])] = pno
            page_rows = [row]
        else:
            page_rows.append(row)

    if page_rows:
        pno = catalog.allocate_page(tname)
        disk.write_page(encode_page_id(tid, pno), page_rows)
        for r in page_rows:
            meta["pk_index"][str(r[pk])] = pno

    meta["row_count"] = len(rows)


def seed_demo_database(
    data_dir: str,
    n_students: int = 800,
    n_courses: int = 100,
    n_enrollments: int = 2000,
    page_size: int = 1024,
    seed: int = 42,
) -> Dict[str, Any]:
    """Wipe and deterministically seed the MiniDB demo directory."""
    if os.path.exists(data_dir):
        shutil.rmtree(data_dir)
    os.makedirs(data_dir, exist_ok=True)

    rng = random.Random(seed)
    catalog = Catalog(data_dir, page_size=page_size)
    disk = FileDisk(catalog)

    catalog.create_table("students", [
        {"name": "id", "type": "INT", "primary_key": True},
        {"name": "name", "type": "TEXT", "primary_key": False},
        {"name": "branch", "type": "TEXT", "primary_key": False},
        {"name": "year", "type": "INT", "primary_key": False},
        {"name": "cgpa", "type": "REAL", "primary_key": False},
    ])
    catalog.create_table("courses", [
        {"name": "id", "type": "INT", "primary_key": True},
        {"name": "code", "type": "TEXT", "primary_key": False},
        {"name": "title", "type": "TEXT", "primary_key": False},
        {"name": "credits", "type": "INT", "primary_key": False},
        {"name": "dept", "type": "TEXT", "primary_key": False},
    ])
    catalog.create_table("enrollments", [
        {"name": "id", "type": "INT", "primary_key": True},
        {"name": "student_id", "type": "INT", "primary_key": False},
        {"name": "course_id", "type": "INT", "primary_key": False},
        {"name": "semester", "type": "TEXT", "primary_key": False},
        {"name": "grade", "type": "TEXT", "primary_key": False},
    ])

    students = [
        {
            "id": i,
            "name": f"{rng.choice(FIRST_NAMES)} {rng.choice(LAST_NAMES)}",
            "branch": rng.choice(BRANCHES),
            "year": rng.randint(1, 4),
            "cgpa": round(rng.uniform(6.0, 9.95), 2),
        }
        for i in range(1, n_students + 1)
    ]
    courses = [
        {
            "id": i,
            "code": f"{BRANCHES[i % len(BRANCHES)]}{100 + i}",
            "title": f"{COURSE_TOPICS[i % len(COURSE_TOPICS)]} {(i // len(COURSE_TOPICS)) + 1}",
            "credits": rng.choice([3, 4]),
            "dept": BRANCHES[i % len(BRANCHES)],
        }
        for i in range(1, n_courses + 1)
    ]
    enrollments = [
        {
            "id": i,
            "student_id": rng.randint(1, n_students),
            "course_id": rng.randint(1, n_courses),
            "semester": rng.choice(SEMESTERS),
            "grade": rng.choices(GRADES, weights=[20, 35, 25, 15, 5])[0],
        }
        for i in range(1, n_enrollments + 1)
    ]

    _bulk_write_table(catalog, disk, "students", students)
    _bulk_write_table(catalog, disk, "courses", courses)
    _bulk_write_table(catalog, disk, "enrollments", enrollments)
    catalog.save()

    return {
        "data_dir": data_dir,
        "page_size": page_size,
        "tables": catalog.list_tables(),
    }
