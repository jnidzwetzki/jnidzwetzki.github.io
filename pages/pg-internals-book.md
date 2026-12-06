---
layout: page
title: PostgreSQL Internals Book
nav_title: PostgreSQL Book
permalink: /pg-internals-book/
feature-img: "assets/img/header/header9.jpeg"
thumbnail: "assets/img/pg-internals-book/cover_thumbnail.jpg"
tags: [Page]
position: 0
---

# Introduction to PostgreSQL Internals

*How to Extend a Relational Database Management System*

When I started working on PostgreSQL internals, I was missing a book that explained how the system works and how to extend it. I found myself reading the source code, which is well written and well documented, but it was hard to get an overview of the system. Then I started to write down my notes. During that time I also supervised a few students working on PostgreSQL-related theses. To give them a good foundation for their work and make it easier for them to get started, I put my notes together and at some point realized that I was actually writing a book.

This project has become a multi-year journey, and I am happy to announce that the book is almost ready. It will be available soon, probably early 2027.

<div style="display: flex; flex-wrap: wrap; gap: 2em; align-items: center; margin: 2em 0;">
  <div style="flex: 0 1 300px;">
    <a href="{{ '/assets/img/pg-internals-book/cover-large.jpg' | relative_url }}"><img src="{{ '/assets/img/pg-internals-book/cover.jpg' | relative_url }}" alt="Cover of the book Introduction to PostgreSQL Internals" style="display: block; width: 100%; height: auto; padding: 0; margin: 0; box-sizing: border-box; border: 1px solid #ddd; box-shadow: 0 4px 16px rgba(0, 0, 0, 0.2);"></a>
  </div>
  <div style="flex: 1 1 280px;" markdown="1">

**Coming soon**

- Roughly 500 pages (still a work in progress)
- Covers PostgreSQL 19
- Free PDF, licensed under [CC BY-NC-SA 4.0](https://creativecommons.org/licenses/by-nc-sa/4.0/)

</div>
</div>

# Who Is This Book For?

The book is intended for readers with a solid grounding in database systems who are comfortable with the basics of the C programming language and understand core concepts of operating systems and systems programming. Further background is explained where it is needed. The book focuses on how PostgreSQL is implemented and how to extend it. It is not a guide to using or administering PostgreSQL.

All examples from the book are available in the [pg-dev-container](https://github.com/jnidzwetzki/pg-dev-container) repository. It provides a ready-to-use development environment with a debug build of PostgreSQL and all the tools needed to develop and debug PostgreSQL and its extensions.

# What's Inside

The book has two main parts, plus an appendix.

**Part I: Architecture**

- PostgreSQL basics: processes, shared memory, the database cluster, the catalog, and query planning and execution
- The network protocol
- Transactions and tuple storage: MVCC, page and tuple layout, TOAST, vacuum, and HOT updates
- Locking and isolation levels
- Buffer management and durability: the shared buffer, checkpoints, and the write-ahead log
- Backup and replication

**Part II: Programming PostgreSQL**

- Implementation basics: lists, hash maps, nodes, memory contexts, and error handling
- Developing extensions: functions, set-returning and aggregate functions, custom data types, GUCs, and hooks
- Accessing data: scanning and sorting tuples, accessing the catalog, and the Server Programming Interface (SPI)
- Query planning and execution: parsing, rewriting, planning, and custom scan nodes

# Sneak Peek

A few pages from the current draft. Click on a page to see it in full size.

{% assign preview_style = "display: block; width: 100%; height: auto; padding: 0; margin: 0; box-sizing: border-box; border: 1px solid #ddd; box-shadow: 0 4px 16px rgba(0, 0, 0, 0.2);" %}
<div style="display: grid; grid-template-columns: repeat(auto-fit, minmax(180px, 1fr)); gap: 1.5em; margin: 2em 0;">
  <figure style="margin: 0;">
    <a href="{{ '/assets/img/pg-internals-book/page-051.jpg' | relative_url }}"><img src="{{ '/assets/img/pg-internals-book/page-051.jpg' | relative_url }}" alt="Book page showing the steps of query processing in PostgreSQL" loading="lazy" style="{{ preview_style }}"></a>
    <figcaption style="text-align: center; font-size: 0.85em; margin-top: 0.5em;">From SQL string to query result</figcaption>
  </figure>
  <figure style="margin: 0;">
    <a href="{{ '/assets/img/pg-internals-book/page-097.jpg' | relative_url }}"><img src="{{ '/assets/img/pg-internals-book/page-097.jpg' | relative_url }}" alt="Book page showing the circular transaction ID space" loading="lazy" style="{{ preview_style }}"></a>
    <figcaption style="text-align: center; font-size: 0.85em; margin-top: 0.5em;">The transaction ID space</figcaption>
  </figure>
  <figure style="margin: 0;">
    <a href="{{ '/assets/img/pg-internals-book/page-174.jpg' | relative_url }}"><img src="{{ '/assets/img/pg-internals-book/page-174.jpg' | relative_url }}" alt="Book page showing the layers involved in reading and writing pages" loading="lazy" style="{{ preview_style }}"></a>
    <figcaption style="text-align: center; font-size: 0.85em; margin-top: 0.5em;">From the executor down to the disk</figcaption>
  </figure>
  <figure style="margin: 0;">
    <a href="{{ '/assets/img/pg-internals-book/back.jpg' | relative_url }}"><img src="{{ '/assets/img/pg-internals-book/back.jpg' | relative_url }}" alt="Back cover of the book" loading="lazy" style="{{ preview_style }}"></a>
    <figcaption style="text-align: center; font-size: 0.85em; margin-top: 0.5em;">Back cover</figcaption>
  </figure>
</div>
